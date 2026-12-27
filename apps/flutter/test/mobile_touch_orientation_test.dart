import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

const _channel = MethodChannel('cn.farlink.app/native');

class _MobileTouch {
  _MobileTouch(this.tester, String platform) {
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(_channel, (call) async {
      switch (call.method) {
        case 'mobileStart':
          return {'host': 'signal.example.test', 'port': 443};
        case 'mobileConnect':
          attempt = call.arguments['attempt'] as int;
          return texture.future;
        case 'mobileCommand':
          final command = Map<String, dynamic>.from(call.arguments as Map);
          commands.add(command);
          return true;
        case 'mobileDisconnect':
        case 'mobileStop':
          return null;
        default:
          throw StateError('Unexpected native call: ${call.method}');
      }
    });
    addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
    controller = FarlinkController(mobilePlatformForTesting: platform);
  }

  final WidgetTester tester;
  final texture = Completer<int>();
  final scale = ValueNotifier(1.0);
  final commands = <Map<String, dynamic>>[];
  int? attempt;
  late final FarlinkController controller;

  Future<void> mount() async {
    tester.view.devicePixelRatio = 2;
    addTearDown(tester.view.reset);
    addTearDown(scale.dispose);
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: ValueListenableBuilder<double>(
          valueListenable: scale,
          child: const FarlinkApp(),
          builder: (_, scale, app) => Transform.scale(scale: scale, child: app),
        ),
      ),
    );
    await tester.pumpAndSettle();
  }

  Future<void> resize(Size logical, FakeViewPadding padding) async {
    tester.view.physicalSize = logical * 2;
    tester.view.padding = padding;
    tester.view.viewPadding = padding;
    await tester.pumpAndSettle();
  }

  Future<void> session(Map<String, Object?> values) async {
    final codec = _channel.codec;
    final bytes = await tester.binding.defaultBinaryMessenger
        .handlePlatformMessage(
          _channel.name,
          codec.encodeMethodCall(
            MethodCall('mobileSession', {'attempt': attempt, ...values}),
          ),
          null,
        );
    if (bytes != null) codec.decodeEnvelope(bytes);
    await tester.pump(const Duration(milliseconds: 120));
  }

  Future<void> send(PointerEvent event) => tester.sendEventToBinding(event);

  Rect picture() => tester.getRect(find.byType(Texture));

  void expectInput(int index, int flag, double x, double y) {
    final command = commands[index];
    expect(command['attempt'], attempt);
    expect(command['action'], 'mouse');
    expect(command['flag'], flag);
    expect(command['x'], closeTo(x, 1e-6), reason: 'native command $command');
    expect(command['y'], closeTo(y, 1e-6), reason: 'native command $command');
  }
}

Offset _point(Rect picture, double x, double y) =>
    Offset(picture.left + picture.width * x, picture.top + picture.height * y);

void main() {
  for (final platform in ['android', 'ios']) {
    testWidgets(
      '$platform mobile rotates a held touch onto the current picture',
      (tester) async {
        final mobile = _MobileTouch(tester, platform);
        await mobile.resize(
          const Size(480, 820),
          const FakeViewPadding(top: 48, bottom: 32),
        );
        await mobile.mount();

        final connecting = mobile.controller.connectById(
          remoteId: 'peer',
          password: 'demo',
        );
        await tester.pump();
        await mobile.session({'status': 'connected'});
        mobile.texture.complete(42);
        await connecting;
        await tester.pump(const Duration(milliseconds: 120));
        expect(find.byType(Texture), findsNothing);
        await tester.tapAt(const Offset(240, 400));
        expect(mobile.commands, isEmpty);

        await mobile.session({'width': 1280, 'height': 720});
        final portrait = mobile.picture();
        // The Android rail covers the edge without resizing the desktop.
        const width = 480.0;
        expect(portrait.width, width);
        expect(portrait.height, width * 9 / 16);
        expect(portrait.top, greaterThan(120));

        // A change without input must not synthesize any transport packet.
        await mobile.resize(
          const Size(820, 480),
          const FakeViewPadding(left: 60, right: 20),
        );
        expect(mobile.commands, isEmpty);
        final start = mobile.picture();
        final touch = TestPointer(40, PointerDeviceKind.touch);
        await mobile.send(touch.down(_point(start, .25, .4)));
        // On Android the rail covers the picture, so a short swipe pans it.
        // Start an actual remote drag before rotating.
        final hold = Duration(milliseconds: platform == 'android' ? 320 : 60);
        await tester.pump(hold);
        mobile.expectInput(0, 1, .25, .4);

        // Hold through a valid metrics/layout change. Flutter still routes this
        // pointer to the original HitTestEntry until Up/Cancel.
        await mobile.resize(
          const Size(480, 820),
          const FakeViewPadding(top: 48, bottom: 32),
        );
        expect(mobile.commands, hasLength(1));
        final next = mobile.picture();
        expect(next, portrait);
        await mobile.send(touch.move(_point(next, .75, .65)));
        expect(mobile.commands, hasLength(2));
        mobile.expectInput(1, 0, .75, .65);

        // Rotate back without lifting: the same pointer uses the picture
        // currently presented, then releases exactly once.
        await mobile.resize(
          const Size(820, 480),
          const FakeViewPadding(left: 60, right: 20),
        );
        expect(mobile.commands, hasLength(2));
        expect(mobile.picture(), start);
        await mobile.send(touch.move(_point(start, .32, .62)));
        await mobile.send(touch.up());
        expect(mobile.commands, hasLength(4));
        mobile.expectInput(2, 0, .32, .62);
        mobile.expectInput(3, 2, .32, .62);

        // Fresh events use the current hit-test transform and the letterbox
        // outside the picture is not a remote touch surface.
        await mobile.resize(
          const Size(480, 820),
          const FakeViewPadding(top: 48, bottom: 32),
        );
        await tester.tapAt(Offset(next.center.dx, next.top - 16));
        expect(mobile.commands, hasLength(4));
        final fresh = TestPointer(41, PointerDeviceKind.touch);
        await mobile.send(fresh.down(_point(next, .2, .3)));
        await mobile.send(fresh.up());
        mobile.expectInput(4, 1, .2, .3);
        mobile.expectInput(5, 2, .2, .3);

        // A notch moving to the other edge translates the picture, even when
        // its fitted dimensions stay identical.
        await mobile.resize(
          const Size(820, 480),
          const FakeViewPadding(left: 60, right: 20),
        );
        expect(mobile.commands, hasLength(6));
        final beforeShift = mobile.picture();
        final captured = TestPointer(42, PointerDeviceKind.touch);
        await mobile.send(captured.down(_point(beforeShift, .45, .4)));
        await tester.pump(hold);
        mobile.expectInput(6, 1, .45, .4);
        await mobile.resize(
          const Size(820, 480),
          const FakeViewPadding(left: 20, right: 60),
        );
        expect(mobile.commands, hasLength(7));
        final shifted = mobile.picture();
        expect(shifted.size, beforeShift.size);
        expect(shifted.left, isNot(beforeShift.left));
        final ignored = TestPointer(43, PointerDeviceKind.touch);
        await mobile.send(ignored.down(_point(shifted, .2, .2)));
        await mobile.send(ignored.move(_point(shifted, .25, .27)));
        await mobile.send(ignored.cancel());
        expect(mobile.commands, hasLength(7));
        await mobile.send(captured.move(_point(shifted, .6, .55)));
        // Invalid transformed locations must not cause a remote move. The
        // subsequent cancellation still releases at the last valid point.
        await mobile.send(captured.move(const Offset(double.nan, double.nan)));
        expect(mobile.commands, hasLength(8));
        mobile.scale.value = 0;
        await tester.pumpAndSettle();
        await mobile.send(captured.move(const Offset(300, 200)));
        expect(mobile.commands, hasLength(8));
        await mobile.send(captured.cancel());
        mobile.scale.value = 1;
        await tester.pumpAndSettle();
        expect(mobile.commands, hasLength(9));
        mobile.expectInput(7, 0, .6, .55);
        mobile.expectInput(8, 2, .6, .55);

        mobile.controller.setWatchOnly(true);
        await tester.pumpAndSettle();
        expect(mobile.commands.last['action'], 'watchOnly');
        final beforeWatch = mobile.commands.length;
        await mobile.resize(const Size(480, 820), const FakeViewPadding());
        await tester.tapAt(mobile.picture().center);
        expect(mobile.commands, hasLength(beforeWatch));
      },
    );
  }
}

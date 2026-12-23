import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/native_bridge.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  test(
    'desktop trackpad capabilities survive a UI copy, unknown peers stay compatible',
    () {
      for (final entry in <Object?, int>{
        null: 0,
        0: 0,
        1: 1,
        2: 2,
        3: 0,
        '1': 0,
      }.entries) {
        final session = RemoteSessionState.fromJson({
          'platform': 'windows',
          'trackpad_backend': entry.key,
        });
        expect(
          session.copyWith(displayName: 'pc').trackpadBackend,
          entry.value,
        );
      }
    },
  );

  testWidgets('late native contacts and taps never cross a viewport change', (
    tester,
  ) async {
    const channel = MethodChannel('cn.farlink.app/native');
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(channel, (_) async => true);
    addTearDown(() {
      FarlinkNativeBridge.setTrackpadCapture(null);
      messenger.setMockMethodCallHandler(channel, null);
    });
    final events = <(int, int, int)>[];
    int bind() => FarlinkNativeBridge.setTrackpadCapture(
      (token, phase, points) => events.add((token, phase, points.length)),
      contacts: true,
    );
    Future<void> send(int token, int phase) async {
      await messenger.handlePlatformMessage(
        channel.name,
        channel.codec.encodeMethodCall(
          MethodCall('onTrackpadFrame', {
            'token': token,
            'phase': phase,
            'points': phase == 0
                ? [
                    [1, 2000, 4000],
                    [3, 3000, 4000],
                  ]
                : [],
          }),
        ),
        null,
      );
    }

    final first = bind();
    await send(first, 0);
    final second = bind();
    await send(first, 2);
    await send(first, 6);
    await send(second, 5);
    await send(second, 6);
    expect(events, [(first, 0, 2), (second, 5, 0), (second, 6, 0)]);
  });
}

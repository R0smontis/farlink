import 'dart:collection';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

class _Overrides extends MapView<String, RemoteSessionState> {
  _Overrides(super.map);

  int lookups = 0;

  @override
  RemoteSessionState? operator [](Object? key) {
    lookups++;
    return super[key];
  }
}

RemoteSessionState _screen({
  String status = 'connected',
  bool watchOnly = false,
  bool viewOnlyLocked = false,
}) => RemoteSessionState(
  remoteId: 'screen',
  displayName: 'Test screen',
  status: status,
  width: 1280,
  height: 720,
  watchOnly: watchOnly,
  viewOnlyLocked: viewOnlyLocked,
);

class _PointerController extends FarlinkController {
  _PointerController(this.mobile) : super(autoStartCore: false) {
    show();
  }

  final bool mobile;
  late _Overrides overrides;
  final pointer = <(int flag, double x, double y, double wheel)>[];
  final keys = <(int keyCode, bool isDown)>[];
  int releases = 0;

  void show({bool fullscreen = false, bool small = false, bool watch = false}) {
    final screen = _screen(watchOnly: watch, viewOnlyLocked: watch);
    overrides = _Overrides({
      screen.remoteId: mobile
          ? screen
          : const RemoteSessionState(
              // UI-only overrides deliberately disagree with native input state.
              remoteId: 'not-the-native-session',
              displayName: '',
              watchOnly: true,
              viewOnlyLocked: true,
            ),
    });
    state = state.copyWith(
      activeSessionId: screen.remoteId,
      activeTextureId: 1,
      fullscreen: fullscreen,
      smallWindowMode: small,
      snapshot: CoreSnapshot(
        local: LocalDeviceState(platform: mobile ? 'android' : 'windows'),
        sessions: mobile ? const [] : [screen],
      ),
      sessionOverrides: overrides,
    );
  }

  void hideTexture() => state = state.copyWith(clearTextureId: true);

  final outputs = <(String, int, bool)>[];

  @override
  void reportHdrOutput(String id, int binding, bool presented) {
    outputs.add((id, binding, presented));
  }

  void showPq({bool watch = false}) {
    state = state.copyWith(
      showStatsOverlay: true,
      snapshot: CoreSnapshot(
        local: const LocalDeviceState(platform: 'macos'),
        sessions: [
          _screen(watchOnly: watch).copyWith(
            media: const SessionMediaState(
              binding: 17,
              hdrRequested: true,
              hdrInput: true,
              decodedBits: 10,
            ),
          ),
        ],
      ),
    );
  }

  @override
  void sendMouse({
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) {
    pointer.add((actionFlag, normX, normY, wheelY));
    super.sendMouse(
      actionFlag: actionFlag,
      normX: normX,
      normY: normY,
      dx: dx,
      dy: dy,
      wheelY: wheelY,
    );
  }

  @override
  void sendKey({required int keyCode, required bool isDown}) {
    keys.add((keyCode, isDown));
    super.sendKey(keyCode: keyCode, isDown: isDown);
  }

  @override
  void releaseSessionInput() {
    releases++;
    super.releaseSessionInput();
  }
}

void main() {
  test('input fields remain native-authoritative or fall back together', () {
    for (final status in ['connecting', 'connected', 'closed']) {
      for (final watch in [false, true]) {
        for (final locked in [false, true]) {
          final native = _screen(
            status: status,
            watchOnly: watch,
            viewOnlyLocked: locked,
          );
          final fallback = RemoteSessionState(
            remoteId: 'different-overlay-id',
            displayName: '',
            status: native.isConnected ? 'connecting' : 'connected',
            watchOnly: !watch,
            viewOnlyLocked: !locked,
            media: const SessionMediaState(binding: 7, microphoneActive: true),
          );
          final noNativeRow = FarlinkAppState(
            activeSessionId: 'screen',
            sessionOverrides: {'screen': fallback},
          );
          expect(noNativeRow.activeSession?.isConnected, isFalse);
          expect(noNativeRow.activeKeyboardSession, isNull);
          expect(noNativeRow.activeSession?.media.microphoneActive, isFalse);
          expect(
            noNativeRow.copyWith(clearActiveSession: true).activeSession,
            isNull,
          );
          final ready = noNativeRow
              .copyWith(snapshot: CoreSnapshot(sessions: [native]))
              .activeSession!;
          expect(
            (
              ready.remoteId,
              ready.isConnected,
              ready.watchOnly,
              ready.viewOnlyLocked,
            ),
            (
              native.remoteId,
              native.isConnected,
              native.watchOnly,
              native.viewOnlyLocked,
            ),
          );
          expect(ready.media.microphoneActive, isFalse);
        }
      }
    }
  });

  testWidgets(
    'Windows keeps the HDR plane active around the network HUD',
    variant: const TargetPlatformVariant({TargetPlatform.windows}),
    (tester) async {
      tester.view.physicalSize = const Size(1500, 1110);
      tester.view.devicePixelRatio = 1.5;
      addTearDown(tester.view.reset);
      final messenger = tester.binding.defaultBinaryMessenger;
      const native = MethodChannel('cn.farlink.app/native');
      final calls = <Map<Object?, Object?>>[];
      messenger.setMockMethodCallHandler(native, (call) async {
        if (call.method != 'hdrViewport') return null;
        calls.add(call.arguments as Map<Object?, Object?>);
        return 1;
      });
      addTearDown(() => messenger.setMockMethodCallHandler(native, null));
      final controller = _PointerController(false)..showPq();
      await tester.pumpWidget(ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: const FarlinkApp(),
      ));
      await tester.pumpAndSettle();
      expect(calls.last['visible'], isTrue);
      expect(calls.last['hudLeft'] as int, greaterThan(0));
      expect(calls.last['hudRight'] as int, greaterThan(calls.last['hudLeft'] as int));
      expect(calls.last['hudBottom'] as int, greaterThan(calls.last['hudTop'] as int));
      expect(controller.outputs, [('screen', 17, true)]);
      await tester.pumpWidget(const SizedBox());
    },
  );
  testWidgets(
    'Mac PQ output stays under the HUD and passes input through the picture',
    variant: const TargetPlatformVariant({TargetPlatform.macOS}),
    (tester) async {
      tester.view.physicalSize = const Size(1000, 740);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final messenger = tester.binding.defaultBinaryMessenger;
      const native = MethodChannel('cn.farlink.app/native');
      int? viewId;
      var presented = false;
      messenger.setMockMethodCallHandler(SystemChannels.platform_views, (call) async {
        if (call.method == 'create') viewId = call.arguments['id'] as int;
        return null;
      });
      messenger.setMockMethodCallHandler(native, (call) async {
        if (call.method == 'hdrViewport') {
          return presented && viewId != null && call.arguments['viewId'] == viewId ? 1 : 0;
        }
        return null;
      });
      addTearDown(() {
        messenger.setMockMethodCallHandler(SystemChannels.platform_views, null);
        messenger.setMockMethodCallHandler(native, null);
      });
      final controller = _PointerController(false)..showPq();
      await tester.pumpWidget(ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: const FarlinkApp(),
      ));
      await tester.pumpAndSettle();
      expect(find.textContaining('0.0% loss'), findsOneWidget);
      expect(controller.outputs, isEmpty);
      presented = true;
      await tester.pump(const Duration(milliseconds: 350));
      expect(controller.outputs, [('screen', 17, true)]);
      final center = tester.getCenter(find.byType(AppKitView));
      final mouse = TestPointer(42, PointerDeviceKind.mouse);
      await tester.sendEventToBinding(mouse.hover(center));
      expect(controller.pointer.last.$2, closeTo(0.5, 0.001));
      expect(controller.pointer.last.$3, closeTo(0.5, 0.001));
      controller.showPq(watch: true);
      await tester.pumpAndSettle();
      expect(find.byType(AppKitView), findsOneWidget);
      expect(find.textContaining('0.0% loss'), findsOneWidget);
      controller.show();
      await tester.pumpAndSettle();
      expect(find.byType(AppKitView), findsNothing);
      expect(find.byType(Texture), findsOneWidget);
      await tester.pumpWidget(const SizedBox());
    },
  );
  testWidgets(
    'pointer bursts, drag buttons, wheel and key routes preserve all events',
    variant: const TargetPlatformVariant({
      TargetPlatform.windows,
      TargetPlatform.macOS,
      TargetPlatform.android,
    }),
    (tester) async {
      tester.view.physicalSize = const Size(1000, 740);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final controller = _PointerController(
        defaultTargetPlatform == TargetPlatform.android,
      );
      await tester.pumpWidget(
        ProviderScope(
          overrides: [
            farlinkControllerProvider.overrideWith((_) => controller),
          ],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      final mouse = TestPointer(41, PointerDeviceKind.mouse);
      final drag = TestPointer(42, PointerDeviceKind.mouse, 2);
      Rect picture() => tester.getRect(find.byType(Texture));
      Future<void> send(PointerEvent event) => tester.sendEventToBinding(event);
      final previous = debugOnRebuildDirtyWidget;
      var builds = 0;
      debugOnRebuildDirtyWidget = (element, builtOnce) {
        previous?.call(element, builtOnce);
        if (element.widget is ControlDeviceView) builds++;
      };
      addTearDown(() => debugOnRebuildDirtyWidget = previous);

      for (final (fullscreen, small) in [
        (false, false),
        (true, false),
        (false, true),
      ]) {
        controller.show(fullscreen: fullscreen, small: small);
        await tester.pumpAndSettle();
        final screen = picture();
        final p = screen.center;
        await send(mouse.hover(p));
        await tester.pump();
        controller.pointer.clear();
        controller.overrides.lookups = 0;
        builds = 0;
        const samples = 128;
        for (var i = 0; i < samples; i++) {
          await send(
            mouse.hover(
              Offset(
                screen.left + screen.width * (.2 + i * .003),
                screen.top + screen.height * .55,
              ),
              timeStamp: Duration(microseconds: i * 1000),
            ),
          );
        }
        await tester.pump();
        expect(builds, 0);
        expect(controller.overrides.lookups, controller.mobile ? samples : 0);
        expect(controller.pointer, hasLength(samples));
        for (var i = 0; i < samples; i++) {
          final event = controller.pointer[i];
          expect(event.$1, 0);
          expect(event.$2, closeTo(.2 + i * .003, 1e-6));
          expect(event.$3, closeTo(.55, 1e-6));
          expect(event.$4, 0);
        }

        controller.pointer.clear();
        await send(drag.down(p, buttons: kPrimaryButton));
        await send(drag.move(p + const Offset(2, 1)));
        await send(
          drag.move(
            p + const Offset(4, 2),
            buttons: kPrimaryButton | kSecondaryButton,
          ),
        );
        await send(
          drag.move(
            screen.bottomRight + const Offset(30, 30),
            buttons: kSecondaryButton,
          ),
        );
        await send(drag.up());
        expect(controller.pointer.map((e) => e.$1), [1, 0, 3, 0, 2, 0, 4]);
        expect(controller.pointer.last, (4, 1, 1, 0));

        controller.pointer.clear();
        await send(drag.down(p, buttons: kTertiaryButton));
        await send(drag.cancel());
        expect(controller.pointer.map((e) => e.$1), [5, 6]);

        controller.pointer.clear();
        await send(mouse.scroll(const Offset(17, -24)));
        expect(controller.pointer, hasLength(2));
        expect(controller.pointer[0].$1, 7);
        expect(controller.pointer[0].$4, closeTo(24 * 1.4, 0.01));
        expect(controller.pointer[1].$1, 8);
        expect(controller.pointer[1].$4, closeTo(-17 * 1.4, 0.01));
      }

      controller.keys.clear();
      controller.overrides.lookups = 0;
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyA);
      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyA);
      expect(controller.keys, [(0x41, true), (0x41, false)]);
      expect(controller.overrides.lookups, controller.mobile ? 3 : 0);
      await tester.sendKeyDownEvent(LogicalKeyboardKey.keyB);
      final beforeUnfocus = controller.releases;
      FocusManager.instance.primaryFocus?.unfocus();
      await tester.pumpAndSettle();
      expect(controller.releases, beforeUnfocus + 1);
      await tester.sendKeyUpEvent(LogicalKeyboardKey.keyB);

      final formerPosition = picture().center;
      controller.hideTexture();
      await tester.pump(const Duration(milliseconds: 120));
      controller.pointer.clear();
      await send(mouse.hover(formerPosition));
      await send(mouse.scroll(const Offset(12, 15)));
      expect(controller.pointer, isEmpty);

      controller.show(watch: true);
      await tester.pumpAndSettle();
      await send(mouse.hover(picture().center));
      await tester.tapAt(picture().center);
      expect(controller.pointer, isEmpty);
    },
  );
}

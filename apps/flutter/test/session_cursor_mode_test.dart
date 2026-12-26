import 'dart:async';
import 'dart:io';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

const _native = MethodChannel('cn.farlink.app/native');
const _hidden = RemoteCursorState(
  shape: 'none',
  visible: false,
  renderMode: 'hidden',
);
const _game = RemoteCursorState(
  shape: 'none',
  visible: false,
  renderMode: 'hidden',
  hiddenByHost: true,
);
const _point = Offset(425, 320);

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false) {
    state = const FarlinkAppState(
      activeSessionId: 'win',
      activeTextureId: 1,
      sessionOverrides: {
        'win': RemoteSessionState(remoteId: 'win', displayName: 'Connecting'),
      },
    );
  }

  final captures = <bool>[];
  final absolute = <int>[];
  final relative = <(double, double)>[];

  void publish(RemoteCursorState cursor, {int savedMode = 0}) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'macos'),
        sessions: [
          RemoteSessionState(
            remoteId: 'win',
            displayName: 'Windows',
            status: 'connected',
            platform: 'windows',
            width: 1280,
            height: 720,
            supportsRelativeMouse: true,
            cursor: cursor,
            cursorMode: savedMode,
            media: const SessionMediaState(binding: 42),
          ),
        ],
      ),
    );
  }

  @override
  Map<String, dynamic>? sendSessionMediaRequest(
    String remoteId,
    Map<String, dynamic> request,
  ) {
    if (request['op'] != 'pointer_capture') return null;
    expect(request['media_binding'], 42);
    captures.add(request['enabled'] as bool);
    return {'ok': true};
  }

  @override
  void sendRelativeMouse({required double dx, required double dy}) =>
      relative.add((dx, dy));

  @override
  void sendMouse({
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) => absolute.add(actionFlag);
}

class _Viewer {
  _Viewer(this.tester);
  final WidgetTester tester;
  final ctrl = _Controller();
  final mouse = TestPointer(42, PointerDeviceKind.mouse);
  final locks = <bool>[];
  Completer<bool>? unlock;
  Map? cursor;

  Future<void> mount(RemoteCursorState host, {int savedMode = 0}) async {
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(_native, (call) async {
      if (call.method == 'setPointerLock') {
        final enabled = call.arguments['enabled'] as bool;
        locks.add(enabled);
        if (!enabled && unlock != null) return unlock!.future;
        return true;
      }
      if (call.method == 'setRemoteCursor') cursor = call.arguments as Map;
      return null;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(_native, null));
    tester.view.physicalSize = const Size(1024, 768);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    ctrl.publish(host, savedMode: savedMode);
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pumpAndSettle();
    await move(_point);
  }

  Future<void> move(Offset point) async {
    await tester.sendEventToBinding(mouse.hover(point));
    await tester.pump();
  }

  Future<void> delta() async {
    await tester.binding.defaultBinaryMessenger.handlePlatformMessage(
      _native.name,
      _native.codec.encodeMethodCall(
        const MethodCall('onRelativeMouseDelta', {'dx': 5, 'dy': -7}),
      ),
      null,
    );
  }

  void expectCursor(MouseCursor expected, String shape) {
    expect(
      tester.binding.mouseTracker.debugDeviceActiveCursor(mouse.device),
      expected,
    );
    if (Platform.isMacOS || Platform.isWindows) {
      expect(cursor?['active'], isTrue);
      expect(cursor?['visible'], shape != 'none');
      expect(cursor?['shape'], shape);
    }
  }
}

void main() {
  const mac = TargetPlatformVariant({TargetPlatform.macOS});

  testWidgets(
    'manual controller mode releases capture before a delayed native unlock',
    variant: mac,
    (tester) async {
      final view = _Viewer(tester);
      await view.mount(_game);
      expect(view.locks, [true]);
      await view.delta();
      expect(view.ctrl.relative, [(5.0, -7.0)]);
      view.unlock = Completer<bool>();
      view.ctrl.setCursorMode(1);
      expect(view.ctrl.captures.last, isFalse);
      view.ctrl.absolute.clear();
      await view.delta();
      await view.move(const Offset(450, 350));
      view.expectCursor(SystemMouseCursors.basic, 'default');
      await tester.sendEventToBinding(view.mouse.down(const Offset(450, 350)));
      await tester.sendEventToBinding(view.mouse.up());
      expect(view.ctrl.absolute, [0, 1, 2]);
      expect(view.ctrl.relative, hasLength(1));
      view.unlock!.complete(true);
      await tester.pump();
      await tester.sendKeyEvent(LogicalKeyboardKey.altLeft);
      await tester.pump(const Duration(milliseconds: 200));
      expect(view.locks, [true, false]);
      view.ctrl.setCursorMode(0);
      await tester.pump();
      expect(view.ctrl.captures.last, isTrue);
      expect(view.locks, [true, false, true]);
    },
  );

  testWidgets(
    'saved controller mode survives the connecting placeholder and explicit smart wins',
    variant: mac,
    (tester) async {
      final view = _Viewer(tester);
      await view.mount(_game, savedMode: 1);
      view.expectCursor(SystemMouseCursors.basic, 'default');
      expect(view.locks, isEmpty);
      view.ctrl.setCursorMode(0);
      await tester.pump();
      expect(view.locks, [true]);
    },
  );

  testWidgets(
    'Cyberpunk hidden menu follows absolute motion, idle player stays hidden',
    variant: mac,
    (tester) async {
      final view = _Viewer(tester);
      await view.mount(RemoteCursorState.initial);
      await tester.pump(const Duration(seconds: 3));
      view.ctrl.publish(_hidden);
      await tester.pump();
      view.expectCursor(SystemMouseCursors.none, 'none');
      view.ctrl.absolute.clear();
      for (var i = 1; i <= 15; i++) {
        await view.move(_point + Offset(i * 8, 0));
        await tester.pump(const Duration(milliseconds: 100));
        view.expectCursor(SystemMouseCursors.basic, 'default');
      }
      expect(view.ctrl.absolute, List.filled(15, 0));
      expect(view.ctrl.captures, [false]);
      expect(view.locks, isEmpty);
      await tester.pump(const Duration(seconds: 2));
      view.expectCursor(SystemMouseCursors.none, 'none');
      view.ctrl.setCursorMode(1);
      await tester.pump();
      view.expectCursor(SystemMouseCursors.basic, 'default');
      view.ctrl.setCursorMode(2);
      await tester.pump();
      await view.move(_point);
      view.expectCursor(SystemMouseCursors.none, 'none');
      expect(view.locks, isEmpty);
    },
  );

  testWidgets(
    'manual selection cancels Alt recapture even if smart is restored',
    variant: mac,
    (tester) async {
      final view = _Viewer(tester);
      await view.mount(_game);
      await tester.sendKeyDownEvent(LogicalKeyboardKey.altLeft);
      view.ctrl.publish(_hidden);
      await tester.pump();
      await tester.pump(const Duration(seconds: 2));
      view.expectCursor(SystemMouseCursors.basic, 'default');
      await tester.sendKeyUpEvent(LogicalKeyboardKey.altLeft);
      expect(view.ctrl.captures.last, isTrue);
      view.ctrl.setCursorMode(1);
      expect(view.ctrl.captures.last, isFalse);
      await tester.pump();
      view.ctrl.setCursorMode(0);
      await tester.pump();
      await view.move(const Offset(450, 350));
      await tester.pump(const Duration(milliseconds: 200));
      expect(view.locks, [true, false, true, false]);
      view.expectCursor(SystemMouseCursors.basic, 'default');
    },
  );

  testWidgets(
    'same-window gameplay releases into a hidden menu and recaptures',
    variant: mac,
    (tester) async {
      final view = _Viewer(tester);
      await view.mount(_game);
      view.ctrl.publish(_hidden);
      await tester.pump();
      await view.move(const Offset(470, 350));
      expect(view.ctrl.captures.last, isFalse);
      view.expectCursor(SystemMouseCursors.basic, 'default');
      view.ctrl.publish(_game);
      await tester.pump();
      await tester.pump();
      expect(view.locks, [true, false, true]);
      view.expectCursor(SystemMouseCursors.none, 'none');
      view.ctrl.absolute.clear();
      await view.move(const Offset(480, 350));
      expect(view.ctrl.absolute, isEmpty);
      await view.delta();
      expect(view.ctrl.relative, [(5.0, -7.0)]);
    },
  );

  testWidgets(
    'embedded frames and separate cursor shapes retain their presentation',
    variant: mac,
    (tester) async {
      final view = _Viewer(tester);
      await view.mount(
        const RemoteCursorState(
          visible: false,
          embedded: true,
          renderMode: 'embedded',
        ),
        savedMode: 1,
      );
      view.expectCursor(SystemMouseCursors.none, 'none');
      view.ctrl.publish(const RemoteCursorState(shape: 'text'), savedMode: 1);
      await tester.pump();
      view.expectCursor(SystemMouseCursors.text, 'text');
      view.ctrl.publish(const RemoteCursorState(shape: 'pointer'), savedMode: 1);
      await tester.pump();
      view.expectCursor(SystemMouseCursors.click, 'pointer');
    },
  );
}

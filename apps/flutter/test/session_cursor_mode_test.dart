import 'dart:async';
import 'dart:io';
import 'dart:ui' show AppLifecycleState;

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/foundation.dart' show ValueKey;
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
  void replaceTexture() => state = state.copyWith(activeTextureId: 77);

  void publish(RemoteCursorState cursor, {int savedMode = 0, bool portrait = false}) {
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
            width: portrait ? 720 : 1280,
            height: portrait ? 1280 : 720,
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
  bool ordered = true;
  int visibilityChecks = 0;
  Future<Map<String, dynamic>?> Function()? videoStats;

  Future<void> mount(RemoteCursorState host, {int savedMode = 0}) async {
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(_native, (call) async {
      if (call.method == 'videoPullStats') {
        expect(call.arguments['remoteId'], 'win');
        expect(call.arguments['textureId'], 1);
        return videoStats?.call();
      }
      if (call.method == 'isSessionWindowOrdered') {
        visibilityChecks++;
        expect(call.arguments['viewId'], tester.view.viewId);
        return ordered;
      }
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

  testWidgets('layout hover cannot warp the Windows cursor', variant: mac, (tester) async {
    final view = _Viewer(tester);
    await view.mount(RemoteCursorState.initial);
    view.ctrl.absolute.clear();
    await tester.sendEventToBinding(view.mouse.hover(const Offset(535, 324)).copyWith(synthesized: true));
    await tester.pump();
    expect(view.ctrl.absolute, isEmpty);
    await view.move(const Offset(538, 330));
    expect(view.ctrl.absolute, [0]);
  });

  testWidgets('Mac reports unique pulls and ignores a stale texture response',
      variant: mac, (tester) async {
    final view = _Viewer(tester);
    const report = {'fps': 113, 'presentedFps': 111, 'skipped': 7, 'waitMs': 5.21, 'maxGapMs': 18.36};
    await view.mount(RemoteCursorState.initial);
    view.videoStats = () async => report;
    await tester.pump(const Duration(seconds: 1));
    await tester.pump();
    final text = view.ctrl.sessionNetworkSummary();
    expect(text, contains('渲染取帧 113 fps'));
    expect(text, contains('系统呈现 111 fps'));
    expect(text, contains('平均等待取帧 5.2 ms'));
    expect(text, contains('最长取帧间隔 18.4 ms'));
    expect(text, contains('取帧前跳过 7 帧'));
    await tester.tap(find.byKey(const ValueKey('session-network-toggle')));
    await tester.pumpAndSettle();
    expect(find.text('最长取帧间隔'), findsOneWidget);
    final pending = Completer<Map<String, dynamic>?>();
    view.videoStats = () => pending.future;
    final request = view.ctrl.refreshVideoPullStats();
    await tester.idle();
    view.ctrl.replaceTexture();
    pending.complete(report);
    await request;
    expect(view.ctrl.sessionNetworkSummary(), isNot(contains('渲染取帧')));
  });

  testWidgets(
    'covered macOS session refreshes on rotation and clock ticks without acquiring focus',
    variant: mac,
    (tester) async {
      final view = _Viewer(tester);
      await view.mount(RemoteCursorState.initial);
      final binding = tester.binding;
      expect(view.visibilityChecks, 0);
      binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
      binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
      try {
        await tester.pump();
        view.ctrl.publish(RemoteCursorState.initial, portrait: true);
        await tester.idle();
        expect(view.visibilityChecks, 1);
        expect(binding.hasScheduledFrame, isTrue);
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        expect(view.visibilityChecks, 2);
        expect(binding.lifecycleState, AppLifecycleState.hidden);
        expect(view.locks, isEmpty);
        view.ordered = false;
        view.ctrl.publish(RemoteCursorState.initial);
        await tester.idle();
        expect(view.visibilityChecks, 3);
        expect(binding.hasScheduledFrame, isFalse);
      } finally {
        binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        await tester.pump();
      }
    },
  );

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

  for (final menu in [RemoteCursorState.initial, _hidden]) {
    testWidgets(
      'Alt click keeps a ${menu.renderMode} Windows menu free until the game captures again',
      variant: const TargetPlatformVariant({TargetPlatform.macOS, TargetPlatform.windows}),
      (tester) async {
        final view = _Viewer(tester);
        await view.mount(_game);
        await tester.sendKeyDownEvent(LogicalKeyboardKey.altLeft);
        view.ctrl.publish(RemoteCursorState.initial);
        await tester.pump();
        const item = Offset(780, 450);
        await view.move(item);
        await tester.sendEventToBinding(view.mouse.down(item));
        await tester.sendEventToBinding(view.mouse.up());
        view.ctrl.publish(menu);
        await tester.pump();
        expect(view.ctrl.absolute, containsAllInOrder([1, 2]));
        view.ctrl.absolute.clear();
        await tester.sendKeyUpEvent(LogicalKeyboardKey.altLeft);
        await tester.pump();
        // Even a single native lock warps the pointer, regardless of what
        // the final state is after the next Windows cursor sample.
        expect(view.locks, [true, false]);
        expect(view.ctrl.captures, [false, true, false]);
        expect(view.ctrl.absolute, isEmpty);
        await view.move(item + const Offset(3, 1));
        expect(view.ctrl.absolute, [0]);
        await tester.pump(const Duration(milliseconds: 250));
        expect(view.locks, [true, false]);
        view.expectCursor(SystemMouseCursors.basic, 'default');
        view.ctrl.publish(_game);
        await tester.pump();
        expect(view.locks, [true, false, true]);
        expect(view.ctrl.captures, [false, true, false, true]);
        await view.delta();
        expect(view.ctrl.relative, [(5.0, -7.0)]);
      },
    );
  }

  testWidgets(
    'a click after bare Alt release immediately resumes absolute menu input',
    variant: mac,
    (tester) async {
      final view = _Viewer(tester);
      await view.mount(_game);
      await tester.sendKeyDownEvent(LogicalKeyboardKey.altRight);
      view.ctrl.publish(RemoteCursorState.initial);
      await tester.pump();
      await tester.sendKeyUpEvent(LogicalKeyboardKey.altRight);
      await tester.pump();
      view.ctrl.absolute.clear();
      await view.move(_point + const Offset(1, 0));
      expect(view.ctrl.absolute, isEmpty);
      await tester.sendEventToBinding(view.mouse.down(_point));
      await tester.sendEventToBinding(view.mouse.up());
      await view.move(_point + const Offset(2, 0));
      expect(view.ctrl.absolute, [1, 2, 0]);
      expect(view.locks, [true, false]);
    },
  );

  testWidgets(
    'manual selection cancels Alt hover protection even if smart is restored',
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
      expect(view.ctrl.captures.last, isFalse);
      view.ctrl.setCursorMode(1);
      expect(view.ctrl.captures.last, isFalse);
      await tester.pump();
      view.ctrl.setCursorMode(0);
      await tester.pump();
      view.ctrl.absolute.clear();
      await view.move(const Offset(450, 350));
      expect(view.ctrl.absolute, [0]);
      await tester.pump(const Duration(milliseconds: 200));
      expect(view.locks, [true, false]);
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

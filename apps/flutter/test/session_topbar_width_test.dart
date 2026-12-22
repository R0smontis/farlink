import 'dart:io';
import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_displays.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _Session extends FarlinkController {
  _Session({required String platform, bool smallWindow = false,
      bool virtual = false, bool busy = false, bool watch = false, bool popOut = false})
    : super(autoStartCore: false) {
    final peer = RemoteSessionState(
      remoteId: 'topbar-width-fixture',
      displayName: '用于验证窄窗口的远端桌面',
      status: 'connected',
      watchOnly: watch,
      width: 1280,
      height: 720,
      traversal: 'direct',
      displays: SessionDisplays.parse({
        'display_binding': 1,
        'display_revision': 1,
        'received_display': 0,
        'platform': platform,
        'can_create_virtual_display': virtual,
        if (virtual) 'owned_virtual_keys': platform == 'macos' ? ['v4'] : ['v4', 'v8'],
        'virtual_display_pending': busy,
        'display_sources': [
          {'display_id': 0, 'name': 'Main', 'display_key': 'native-main'},
          if (!virtual)
            {'display_id': 3, 'name': 'Second', 'display_key': 'native-second'}
          else ...[
            {'display_id': 3, 'name': 'Virtual A', 'display_key': 'v4', 'is_virtual': true},
            if (platform != 'macos')
              {'display_id': 7, 'name': 'Virtual B', 'display_key': 'v8', 'is_virtual': true},
            {'display_id': 8, 'name': 'Other', 'display_key': 'other', 'is_virtual': true},
          ],
        ],
      }),
    );
    state = FarlinkAppState(
      activeSessionId: peer.remoteId,
      sessionViewId: popOut ? 999 : null,
      smallWindowMode: smallWindow,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: platform),
        sessions: [peer],
      ),
    );
  }

  int dragCount = 0;
  final nativeRestoreStarted = Completer<void>();
  final restore = Completer<void>();
  final requests = <bool>[];
  final displayRequests = <Map<String, dynamic>>[];
  final watchRequests = <bool>[];
  int networkRequests = 0;

  Map<String, dynamic> displayTool(String id, Map<String, dynamic> command) {
    displayRequests.add(command);
    return {'ok': true};
  }

  @override
  void setWatchOnly(bool watchOnly) => watchRequests.add(watchOnly);

  @override
  void toggleStatsOverlay() => networkRequests++;

  bool get smallWindow => state.smallWindowMode;

  @override
  Future<void> setSmallWindowMode(bool enabled) {
    requests.add(enabled);
    return super.setSmallWindowMode(enabled);
  }

  Future<Object?> holdNativeRestore() async {
    nativeRestoreStarted.complete();
    await restore.future;
    return null;
  }
}

Future<void> _mount(
  WidgetTester tester,
  _Session fixture,
  Size size, {
  double scale = 1,
}) async {
  tester.view.physicalSize = size;
  tester.view.devicePixelRatio = 1;
  tester.platformDispatcher.textScaleFactorTestValue = scale;
  addTearDown(tester.view.reset);
  addTearDown(tester.platformDispatcher.clearTextScaleFactorTestValue);
  addTearDown(() {
    if (!fixture.restore.isCompleted) fixture.restore.complete();
  });
  final messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  const window = MethodChannel('window_manager');
  const native = MethodChannel('cn.farlink.app/native');
  // The cloud test uses window_manager on Linux; a local Mac test takes the
  // real Swift bridge branch. Both use the production controller and hold
  // the first mocked restore request while a 440-point normal bar is shown.
  messenger.setMockMethodCallHandler(window, (call) async {
    return switch (call.method) {
      'isMaximized' => false,
      'setAlwaysOnTop' => await fixture.holdNativeRestore(),
      'setOpacity' || 'setBounds' || 'setTitleBarStyle' => null,
      _ => throw UnsupportedError('Unexpected window call: ${call.method}'),
    };
  });
  messenger.setMockMethodCallHandler(native, (call) async {
    return switch (call.method) {
      'isSessionWindowMaximized' => false,
      'trafficLightCenter' || 'setSessionAspect' || 'setSessionWindowTitle' || 'fitSessionWindow' => null,
      'startSessionWindowDrag' => fixture.dragCount++,
      'setSmallWindowMode' => await fixture.holdNativeRestore(),
      _ => throw UnsupportedError('Unexpected native call: ${call.method}'),
    };
  });
  addTearDown(() => messenger.setMockMethodCallHandler(window, null));
  addTearDown(() => messenger.setMockMethodCallHandler(native, null));
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith((_) => fixture),
        sessionDisplayToolProvider.overrideWithValue(fixture.displayTool),
      ],
      child: const FarlinkApp(),
    ),
  );
  await tester.pump(const Duration(milliseconds: 120));
}

Finder _namedIcon(String label) => find.byWidgetPredicate(
  (widget) => widget is Icon && widget.semanticLabel == label,
);

Finder _semantic(String label) => find.byWidgetPredicate(
  (widget) => widget is Semantics && widget.properties.label == label,
);

Finder _button(Finder label) =>
    find.ancestor(of: label, matching: find.byType(ShadButton)).first;

void main() {
  testWidgets('Top bar dismisses the control center without swallowing a drag', (tester) async {
    final session = _Session(platform: 'windows', popOut: true);
    await _mount(tester, session, const Size(1440, 790));
    await tester.tap(find.text('控制中心'));
    await tester.pump(const Duration(milliseconds: 200));
    expect(find.text('观看模式'), findsOneWidget);
    final drag = find.byWidgetPredicate((w) => w.runtimeType.toString() == '_SessionWindowDragArea');
    final region = drag.evaluate().map((e) => tester.getRect(find.byWidget(e.widget)))
        .reduce((a, b) => a.width > b.width ? a : b);
    final pointer = await tester.startGesture(region.centerRight - const Offset(12, 0));
    await tester.pump();
    await pointer.moveBy(const Offset(60, 5));
    await tester.pump();
    await pointer.up();
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.text('观看模式'), findsNothing);
    expect(session.watchRequests, isEmpty);
    if (Platform.isWindows || Platform.isMacOS) expect(session.dragCount, 1);
    expect(tester.takeException(), isNull);
  }, variant: const TargetPlatformVariant({TargetPlatform.windows}));

  testWidgets(
    'small-window restore keeps the regular bar usable during resize',
    (tester) async {
      final session = _Session(platform: 'macos', smallWindow: true);
      await _mount(tester, session, const Size(440, 276));
      expect(tester.takeException(), isNull);
      await tester.tap(find.byIcon(LucideIcons.maximize2));
      await tester.pump(const Duration(milliseconds: 120));
      expect(session.smallWindow, isFalse);
      expect(session.requests, [false]);
      expect(session.nativeRestoreStarted.isCompleted, isTrue);
      expect(session.restore.isCompleted, isFalse);
      expect(
        tester.takeException(),
        isNull,
        reason: 'regular bar at 440 width',
      );
      final compactMenu = _semantic('控制中心').hitTestable();
      expect(compactMenu, findsOneWidget);
      final menuElement = tester.element(_button(compactMenu));
      expect(_semantic('安全状态').hitTestable(), findsOneWidget);
      await tester.tap(_semantic('Second').hitTestable());
      expect(_namedIcon('观看模式'), findsNothing);
      await tester.tap(compactMenu);
      await tester.pump(const Duration(milliseconds: 120));
      await tester.tap(find.text('观看模式'));
      await tester.pump(const Duration(milliseconds: 120));
      await tester.tap(_namedIcon('网络状态：直连'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(session.displayRequests.single, {
        'op': 'select_display_source', 'display_binding': 1, 'display_revision': 1,
        'display_id': 3, 'display_key': 'native-second',
      });
      expect(session.watchRequests, [true]);
      expect(find.text('网络延时'), findsOneWidget);
      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pump(const Duration(milliseconds: 120));
      await tester.tap(compactMenu);
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.text('窗口'), findsOneWidget);
      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.text('窗口'), findsNothing);

      tester.view.physicalSize = const Size(920, 680);
      session.restore.complete();
      await tester.pump(const Duration(milliseconds: 120));
      final normalMenu = find.text('控制中心').hitTestable();
      expect(normalMenu, findsOneWidget);
      expect(tester.element(_button(normalMenu)), same(menuElement));
      expect(find.text('显示屏 1 (Main)').hitTestable(), findsOneWidget);
      expect(find.text('显示屏 4 (Second)').hitTestable(), findsOneWidget);
      expect(tester.takeException(), isNull);
    },
    variant: const TargetPlatformVariant({TargetPlatform.macOS}),
  );

  testWidgets('device name precedes tabs and closing a virtual tab targets only that display',
      (tester) async {
    final session = _Session(platform: 'windows', virtual: true);
    await _mount(tester, session, const Size(1440, 790));
    expect(tester.getRect(find.byKey(const ValueKey('session-device-title'))).right,
        lessThan(tester.getRect(find.text('显示屏 1 (Main)')).left));
    expect(find.byKey(const ValueKey('close-virtual-native-main')), findsNothing);
    expect(find.byKey(const ValueKey('close-virtual-other')), findsNothing);
    final close = find.byKey(const ValueKey('close-virtual-v8'));
    expect(tester.getRect(close).left, greaterThan(tester.getRect(find.text('显示屏 8 (Virtual B)')).right));
    await tester.tap(close);
    await tester.pump();
    expect(session.displayRequests.single, {
      'op': 'release_virtual_display', 'display_binding': 1, 'display_key': 'v8',
    });
    final create = find.byKey(const ValueKey('session-virtual-display'));
    final button = tester.widget<ShadButton>(create);
    expect(button.backgroundColor?.a, 0);
    expect(button.hoverBackgroundColor?.a, greaterThan(0));
    await tester.tap(create);
    expect(session.displayRequests.last, {'op': 'create_virtual_display', 'display_binding': 1});
  }, variant: const TargetPlatformVariant({TargetPlatform.windows}));

  for (final blocked in ['pending', 'watch']) {
    testWidgets('virtual tab close is disabled during $blocked', (tester) async {
      final session = _Session(platform: 'macos', virtual: true,
          busy: blocked == 'pending', watch: blocked == 'watch');
      await _mount(tester, session, const Size(980, 660));
      expect(find.byKey(const ValueKey('session-virtual-display')), findsNothing);
      final close = find.byKey(const ValueKey('close-virtual-v4'));
      expect(tester.widget<ShadButton>(close).onPressed, isNull);
      await tester.tap(close, warnIfMissed: false);
      expect(session.displayRequests, isEmpty);
    }, variant: const TargetPlatformVariant({TargetPlatform.macOS}));
  }

  for (final scale in [1.0, 2.0]) {
    testWidgets('desktop minimum width at text scale $scale', (tester) async {
      final session = _Session(platform: 'windows');
      await _mount(tester, session, const Size(780, 560), scale: scale);
      expect(
        tester.takeException(),
        isNull,
        reason: 'Windows native captions fit',
      );
      final menu = scale == 1 ? find.text('控制中心') : _semantic('控制中心');
      expect(menu.hitTestable(), findsOneWidget);
      expect(_semantic('最小化').hitTestable(), findsOneWidget);
      expect(_semantic('最大化').hitTestable(), findsOneWidget);
      expect(_semantic('关闭远控窗口').hitTestable(), findsOneWidget);
      if (scale == 1) {
        expect(find.text('显示屏 1 (Main)').hitTestable(), findsOneWidget);
        expect(find.text('显示屏 4 (Second)').hitTestable(), findsOneWidget);
        expect(find.text('观看模式'), findsNothing);
      } else {
        expect(_semantic('Main').hitTestable(), findsOneWidget);
        expect(_semantic('Second').hitTestable(), findsOneWidget);
        expect(_namedIcon('网络状态：直连').hitTestable(), findsOneWidget);
        expect(_namedIcon('观看模式'), findsNothing);
      }
    }, variant: const TargetPlatformVariant({TargetPlatform.windows}));
  }

}

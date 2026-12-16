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
  _Session({required String platform, bool smallWindow = false})
    : super(autoStartCore: false) {
    final peer = RemoteSessionState(
      remoteId: 'topbar-width-fixture',
      displayName: '用于验证窄窗口的远端桌面',
      status: 'connected',
      width: 1280,
      height: 720,
      traversal: 'direct',
      displays: SessionDisplays.parse({
        'display_binding': 1,
        'display_revision': 1,
        'received_display': 0,
        'display_sources': [
          {'display_id': 0, 'name': 'Main', 'display_key': 'native-main'},
          {'display_id': 3, 'name': 'Second', 'display_key': 'native-second'},
        ],
      }),
    );
    state = FarlinkAppState(
      activeSessionId: peer.remoteId,
      smallWindowMode: smallWindow,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: platform),
        sessions: [peer],
      ),
    );
  }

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
      'setOpacity' || 'setBounds' => null,
      _ => throw UnsupportedError('Unexpected window call: ${call.method}'),
    };
  });
  messenger.setMockMethodCallHandler(native, (call) async {
    return switch (call.method) {
      'trafficLightCenter' => null,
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
      await tester.tap(_namedIcon('观看模式'));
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
      expect(find.text('1·Main').hitTestable(), findsOneWidget);
      expect(find.text('4·Second').hitTestable(), findsOneWidget);
      expect(tester.takeException(), isNull);
    },
    variant: const TargetPlatformVariant({TargetPlatform.macOS}),
  );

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
        expect(find.text('1·Main').hitTestable(), findsOneWidget);
        expect(find.text('4·Second').hitTestable(), findsOneWidget);
        expect(find.text('观看模式').hitTestable(), findsOneWidget);
      } else {
        expect(_semantic('Main').hitTestable(), findsOneWidget);
        expect(_semantic('Second').hitTestable(), findsOneWidget);
        expect(_namedIcon('网络状态：直连').hitTestable(), findsOneWidget);
        expect(_namedIcon('观看模式').hitTestable(), findsOneWidget);
      }
    }, variant: const TargetPlatformVariant({TargetPlatform.windows}));
  }

}

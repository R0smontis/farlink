import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/foreground_shortcuts.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _Fixture extends FarlinkController {
  _Fixture({required bool supported, bool watchOnly = false}) : super(autoStartCore: false) {
    final peer = RemoteSessionState(
      remoteId: 'keyboard-capability-fixture',
      displayName: 'Fixture peer',
      status: 'connected',
      width: 1280,
      height: 720,
      platform: 'windows',
      supportsRelativeMouse: supported,
      ctrlCommandSwap: supported ? false : null,
      watchOnly: watchOnly,
    );
    state = FarlinkAppState(
      activeSessionId: peer.remoteId,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: 'macos',
          foregroundShortcuts: supported ? ForegroundShortcuts.defaults : null,
        ),
        sessions: [peer],
      ),
    );
  }

  final keys = <(int, bool)>[];
  final swapRequests = <bool>[];

  @override
  void sendDesktopKeyEdge(String remoteId, int keyCode, bool isDown) {
    keys.add((keyCode, isDown));
  }

  @override
  void setCtrlCommandSwap(String remoteId, bool enabled) {
    swapRequests.add(enabled);
    // Simulate the native preference readback after an accepted write.
    final snapshot = state.snapshot;
    state = state.copyWith(snapshot: CoreSnapshot(
      coreLoaded: snapshot.coreLoaded,
      local: snapshot.local,
      sessions: [snapshot.sessions.single.copyWith(ctrlCommandSwap: enabled)],
    ));
  }
}

Finder _row(String label) => find.ancestor(of: find.text(label), matching: find.byType(GestureDetector)).first;
Finder _check(String label) => find.descendant(of: _row(label), matching: find.byIcon(LucideIcons.check));

Future<void> _mount(WidgetTester tester, _Fixture fixture, double width) async {
  tester.view.physicalSize = Size(width, 800);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  final compact = width < 500;
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => fixture)],
      child: compact
          ? ShadApp(
              theme: buildFarlinkTheme(Brightness.light),
              home: ControlCenterMenu(
                anchor: const Rect.fromLTWH(0, 0, 100, 36),
                onClose: () {},
                onZoom: (_) {},
                actualSize: false,
                onActualSize: (_) {},
                pinnedToolbar: false,
                onTogglePinnedToolbar: () {},
                fullscreenBallHidden: false,
                onToggleFullscreenBall: () {},
              ),
            )
          : const FarlinkApp(),
    ),
  );
  await tester.pump(const Duration(milliseconds: 120));
  if (!compact) {
    await tester.tap(find.text('控制中心'));
    await tester.pump(const Duration(milliseconds: 120));
  }
  await tester.tap(find.text('外设'));
  await tester.pump(const Duration(milliseconds: 120));
}

void main() {
  const mac = TargetPlatformVariant({TargetPlatform.macOS});
  const swap = '交换 Ctrl 与 Command';
  testWidgets('game axis preference is available for a relative Windows session', variant: mac, (tester) async {
    await _mount(tester, _Fixture(supported: true), 1000);
    const invert = '反转游戏视角 Y 轴';
    expect(_check(invert), findsNothing);
    await tester.ensureVisible(find.text(invert));
    await tester.tap(find.text(invert));
    await tester.pump(const Duration(milliseconds: 120));
    expect(_check(invert), findsOneWidget);
  });
  for (final width in [1000.0, 480.0]) {
    testWidgets('system shortcuts are captured natively, not sent from a menu row, at $width', variant: mac, (tester) async {
      final fixture = _Fixture(supported: true, watchOnly: width < 500);
      await _mount(tester, fixture, width);
      expect(find.textContaining('发送 Alt+Tab'), findsNothing);
      expect(tester.widget<GestureDetector>(_row('系统快捷键')).onTap, isNull);
      if (width < 500) {
        expect(tester.widget<GestureDetector>(_row(swap)).onTap, isNull);
      } else {
        expect(_check(swap), findsNothing);
        await tester.ensureVisible(find.text(swap));
        await tester.tap(find.text(swap));
        await tester.pump(const Duration(milliseconds: 120));
        expect(fixture.swapRequests, [true]);
        expect(_check(swap), findsOneWidget);
      }
    });
  }

  testWidgets('older core does not advertise a writable keyboard preference', variant: mac, (tester) async {
    await _mount(tester, _Fixture(supported: false), 1000);
    expect(find.text(swap), findsNothing);
    expect(tester.widget<GestureDetector>(_row('配置快捷键')).onTap, isNull);
    expect(find.text('当前桌面核心不支持保存快捷键设置。'), findsOneWidget);
  });
}

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _Fixture extends FarlinkController {
  _Fixture() : super(autoStartCore: false) {
    const peer = RemoteSessionState(
      remoteId: 'keyboard-capability-fixture',
      displayName: 'Fixture peer',
      status: 'connected',
      width: 1280,
      height: 720,
      platform: 'windows',
      sendSystemShortcuts: true,
    );
    state = FarlinkAppState(
      activeSessionId: peer.remoteId,
      snapshot: const CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: 'windows'),
        sessions: [peer],
      ),
    );
  }

  FarlinkAppState get current => state;
}

Finder _row(String label) => find
    .ancestor(of: find.text(label), matching: find.byType(GestureDetector))
    .first;

Finder _check(String label) =>
    find.descendant(of: _row(label), matching: find.byIcon(LucideIcons.check));

Future<void> _mount(WidgetTester tester, _Fixture fixture, double width) async {
  tester.view.physicalSize = Size(width, 800);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  final compact = width < 500;
  var swap = false;
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => fixture)],
      // The compact test mounts the actual menu without assuming the desktop
      // title bar fits below its current minimum layout width.
      child: compact
          ? ShadApp(
              theme: buildFarlinkTheme(Brightness.light),
              home: StatefulBuilder(
                builder: (context, setState) => ControlCenterMenu(
                  anchor: const Rect.fromLTWH(0, 0, 100, 36),
                  onClose: () {},
                  onZoom: (_) {},
                  actualSize: false,
                  onActualSize: (_) {},
                  pinnedToolbar: false,
                  onTogglePinnedToolbar: () {},
                  fullscreenBallHidden: false,
                  onToggleFullscreenBall: () {},
                  swapCtrlCommand: swap,
                  onToggleCtrlCommand: () => setState(() => swap = !swap),
                ),
              ),
            )
          : const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
  if (!compact) {
    await tester.tap(find.text('控制中心'));
    await tester.pumpAndSettle();
  }
  await tester.tap(find.text('外设'));
  await tester.pumpAndSettle();
}

void main() {
  const fakeRows = [
    ('发送系统快捷键到被控端', '系统保留的组合键由本机处理，不能在此配置转发。'),
    ('配置快捷键', '暂不支持自定义会话快捷键。'),
    ('配置 Windows 按键映射', '暂不支持自定义 Windows 按键映射。'),
  ];
  for (final width in [1000.0, 480.0]) {
    testWidgets(
      'unimplemented keyboard controls stay disabled at width $width',
      (tester) async {
        final fixture = _Fixture();
        await _mount(tester, fixture, width);
        for (final (title, explanation) in fakeRows) {
          final row = _row(title);
          expect(tester.widget<GestureDetector>(row).onTap, isNull);
          expect(
            find.descendant(of: row, matching: find.text('未接入')),
            findsOneWidget,
          );
          expect(
            find.descendant(of: row, matching: find.text(explanation)),
            findsOneWidget,
          );
          expect(_check(title), findsNothing);
          await tester.ensureVisible(find.text(title));
          await tester.tap(find.text(title), warnIfMissed: false);
          await tester.pumpAndSettle();
        }
        expect(fixture.current.latestToast, isNull);
        expect(fixture.current.sessionOverrides, isEmpty);
        expect(fixture.current.activeSession?.sendSystemShortcuts, isTrue);

        const real = '使用 macOS 快捷键';
        expect(tester.widget<GestureDetector>(_row(real)).onTap, isNotNull);
        expect(_check(real), findsNothing);
        await tester.ensureVisible(find.text(real));
        await tester.tap(find.text(real));
        await tester.pumpAndSettle();
        expect(_check(real), findsOneWidget);
      },
    );
  }
}

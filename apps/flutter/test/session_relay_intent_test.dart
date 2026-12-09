import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _RelayController extends FarlinkController {
  _RelayController() : super(autoStartCore: false) {
    state = const FarlinkAppState(
      activeSessionId: 'relay-test-peer',
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(platform: 'macos'),
        sessions: [
          RemoteSessionState(
            remoteId: 'relay-test-peer',
            displayName: 'Test host',
            status: 'connected',
            traversal: 'relay',
            network: SessionNetworkStats(encrypted: false),
          ),
        ],
      ),
    );
  }

  FarlinkAppState get current => state;
}

void main() {
  testWidgets('relay is unavailable as an in-session action', (tester) async {
    tester.view.physicalSize = const Size(1200, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final controller = _RelayController();
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: ControlCenterMenu(
            anchor: const Rect.fromLTWH(45, 20, 70, 32),
            onClose: () {},
            onZoom: (_) {},
            actualSize: false,
            onActualSize: (_) {},
            pinnedToolbar: false,
            onTogglePinnedToolbar: () {},
            fullscreenBallHidden: false,
            onToggleFullscreenBall: () {},
            swapCtrlCommand: false,
            onToggleCtrlCommand: () {},
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    await tester.tap(find.text('画质'));
    await tester.pumpAndSettle();

    final relay = find.text('使用安全中转连接');
    await tester.ensureVisible(relay);
    expect(find.text('不可切换'), findsOneWidget);
    expect(find.text('当前会话不能切换中转；实际连接方式见网络状态。'), findsOneWidget);
    final gesture = tester
        .element(relay)
        .findAncestorWidgetOfExactType<GestureDetector>();
    expect(gesture, isNotNull);
    expect(gesture!.onTap, isNull);

    await tester.tap(relay, warnIfMissed: false);
    await tester.pumpAndSettle();
    expect(controller.current.latestToast, isNull);
    expect(controller.current.sessionOverrides, isEmpty);
    expect(controller.current.activeSession?.traversal, 'relay');
    expect(controller.current.activeSession?.network.encrypted, isFalse);
  });
}

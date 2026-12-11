import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _RelayController extends FarlinkController {
  _RelayController([
    RemoteSessionState session = const RemoteSessionState(
      remoteId: 'relay-test-peer',
      displayName: 'Test host',
      status: 'connected',
      traversal: 'direct',
      connectionMode: 'auto',
      network: SessionNetworkStats(encrypted: true),
    ),
  ]) : super(autoStartCore: false) {
    state = FarlinkAppState(
      activeSessionId: session.remoteId,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'macos'),
        sessions: [session],
      ),
    );
  }

  final modeSwitches = <(String, String)>[];

  @override
  Future<String?> switchSessionConnectionMode(
    String remoteId,
    String mode, {
    String? lanAddress,
    int? lanPort,
    bool persist = false,
  }) async {
    modeSwitches.add((remoteId, mode));
    return null;
  }

  FarlinkAppState get current => state;
}

void main() {
  testWidgets('unencrypted sessions cannot request a one-time TURN route', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(1200, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final controller = _RelayController(
      const RemoteSessionState(
        remoteId: 'relay-test-peer',
        displayName: 'Test host',
        status: 'connected',
        traversal: 'relay',
        network: SessionNetworkStats(encrypted: false),
        media: SessionMediaState(
          binding: 1,
          turnUnavailable: 'encryption_required',
        ),
      ),
    );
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
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    await tester.tap(find.text('画质'));
    await tester.pumpAndSettle();

    final relay = find.text('使用安全中转连接');
    await tester.ensureVisible(relay);
    expect(find.text('需要已确认加密的会话。'), findsOneWidget);
    expect(find.text('TURN/UDP'), findsNothing);
    expect(find.text('TURN/TCP'), findsNothing);
    final gesture = tester
        .element(relay)
        .findAncestorWidgetOfExactType<GestureDetector>();
    expect(gesture, isNotNull);
    expect(gesture!.onTap, isNull);
  });

  testWidgets('connection mode submenu switches and reconnects mode', (
    tester,
  ) async {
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
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();

    final modeMenu = find.text('连接方式');
    await tester.ensureVisible(modeMenu);
    await tester.tap(modeMenu);
    await tester.pumpAndSettle();

    expect(find.text('自动（推荐）'), findsOneWidget);
    expect(find.text('直连'), findsOneWidget);
    expect(find.text('打洞（P2P）'), findsOneWidget);
    expect(find.text('中继'), findsOneWidget);

    await tester.tap(find.text('中继'));
    await tester.pumpAndSettle();
    expect(controller.modeSwitches, [('relay-test-peer', 'relay')]);
  });
}

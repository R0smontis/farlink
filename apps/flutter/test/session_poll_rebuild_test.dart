import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/session/session_network_panel.dart';
import 'package:farlink_app/ui/split_home/mobile_home_shell.dart';
import 'package:farlink_app/ui/split_home/remote_assist_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _PollController extends FarlinkController {
  _PollController(this.mobile) : super(autoStartCore: false);

  final bool mobile;
  int version = 0;
  int micSuspends = 0;
  @override
  void suspendSessionMicrophone() => micSuspends++;


  // Simulate the provider outputs of the desktop snapshot and mobile event
  // routes. This exercises the actual session widgets without a native peer.
  void sample({RemoteSessionState? session}) {
    state = state.copyWith(
      section: HomeSection.remoteAssist,
      activeSessionId: session?.remoteId,
      clearActiveSession: session == null,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        stateVersion: ++version,
        local: LocalDeviceState(platform: mobile ? 'android' : 'macos'),
        sessions: !mobile && session != null ? [session] : const [],
      ),
      sessionOverrides: mobile && session != null
          ? {session.remoteId: session}
          : const {},
    );
  }
}

void main() {
  testWidgets('changing desktop focus keeps voice until actual suspension', (tester) async {
    tester.view.physicalSize = const Size(1024, 768);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final controller = _PollController(false)
      ..sample(session: const RemoteSessionState(remoteId: 'mic', displayName: 'Voice',
        width: 1920, height: 1080, status: 'connected'));
    await tester.pumpWidget(ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: const FarlinkApp(),
    ));
    await tester.pump(const Duration(milliseconds: 120));
    final view = tester.state(find.byType(ControlDeviceView)) as WidgetsBindingObserver;
    view.didChangeAppLifecycleState(AppLifecycleState.inactive);
    view.didChangeAppLifecycleState(AppLifecycleState.hidden);
    view.didChangeAppLifecycleState(AppLifecycleState.resumed);
    expect(controller.micSuspends, 0);
    view.didChangeAppLifecycleState(AppLifecycleState.paused);
    expect(controller.micSuspends, 1);
    view.didChangeAppLifecycleState(AppLifecycleState.resumed);
    await tester.pumpWidget(const SizedBox.shrink());
    await tester.pump(const Duration(seconds: 1));
  });

  for (final mobile in [false, true]) {
    testWidgets(
      '${mobile ? 'Mobile events' : 'Desktop snapshots'} isolate network-only rebuilds',
      (tester) async {
        tester.view.physicalSize = const Size(1024, 768);
        tester.view.devicePixelRatio = 1;
        addTearDown(tester.view.reset);
        final controller = _PollController(mobile)..sample();
        await tester.pumpWidget(
          ProviderScope(
            overrides: [
              farlinkControllerProvider.overrideWith((_) => controller),
            ],
            child: const FarlinkApp(),
          ),
        );
        await tester.pump(const Duration(milliseconds: 120));
        expect(
          find.byType(mobile ? MobileHomeShell : RemoteAssistPage),
          findsOneWidget,
        );

        var rootBuilds = 0;
        var sessionBuilds = 0;
        var panelBuilds = 0;
        final previous = debugOnRebuildDirtyWidget;
        debugOnRebuildDirtyWidget = (element, builtOnce) {
          previous?.call(element, builtOnce);
          final widget = element.widget;
          if (widget.runtimeType.toString() == '_FarlinkRootHost') rootBuilds++;
          if (widget is ControlDeviceView) sessionBuilds++;
          if (widget is SessionNetworkPanel) panelBuilds++;
        };
        addTearDown(() => debugOnRebuildDirtyWidget = previous);

        for (var i = 0; i < 12; i++) {
          controller.sample();
          await tester.pump();
        }
        final idleRootBuilds = rootBuilds;

        final session = RemoteSessionState(
          remoteId: 'peer',
          displayName: 'Peer',
          width: 1920,
          height: 1080,
        );
        controller.sample(session: session);
        await tester.pump(const Duration(milliseconds: 120));
        if (!mobile) {
          expect(find.byKey(const ValueKey('session-network-toggle')), findsOneWidget);
        } else {
          expect(find.text('操作'), findsOneWidget);
        }
        final connected = session.copyWith(
          status: 'connected',
          traversal: 'direct',
        );
        controller.sample(session: connected);
        await tester.pump(const Duration(milliseconds: 120));
        expect(find.text('直连'), findsNothing);
        expect(find.text('网络状态'), findsNothing);
        rootBuilds = sessionBuilds = panelBuilds = 0;

        RemoteSessionState reading(int index) => connected.copyWith(
          fps: 60,
          network: SessionNetworkStats(
            rttMs: index + .5,
            videoBitrateBps: 3400000,
            videoLoss: .01,
            encrypted: true,
          ),
        );
        for (var i = 1; i <= 12; i++) {
          controller.sample(session: reading(i));
          await tester.pump();
        }
        final hiddenBuilds = (rootBuilds, sessionBuilds, panelBuilds);
        if (mobile) {
          await tester.tap(find.text('操作'));
          await tester.pump(const Duration(milliseconds: 120));
          await tester.tap(find.text('网络状态'));
          await tester.pump(const Duration(milliseconds: 120));
          expect(find.text('12.5 ms'), findsWidgets);
          rootBuilds = sessionBuilds = panelBuilds = 0;
          for (var i = 13; i <= 24; i++) {
            controller.sample(session: reading(i));
            await tester.pump();
          }
          expect(find.text('24.5 ms'), findsWidgets);
          expect((rootBuilds, sessionBuilds), (0, 0));
          controller.sample(session: reading(24).copyWith(traversal: 'relay'));
          await tester.pump(const Duration(milliseconds: 120));
          expect(find.text('安全中转连接'), findsWidgets);
          await tester.tapAt(const Offset(10, 10));
          await tester.pump(const Duration(milliseconds: 120));
        } else {
          await tester.tap(find.byKey(const ValueKey('session-network-toggle')));
          await tester.pump(const Duration(milliseconds: 120));
          expect(find.byType(SessionNetworkPanel), findsOneWidget);
          final toggleRect = tester.getRect(
            find.byKey(const ValueKey('session-network-toggle')),
          );
          final panelRect = tester.getRect(
            find.byKey(const ValueKey('session-network-popover-card')),
          );
          expect(panelRect.top, greaterThanOrEqualTo(toggleRect.bottom - 2));
          expect(find.text('12.5 ms'), findsWidgets);
          rootBuilds = sessionBuilds = panelBuilds = 0;
          for (var i = 13; i <= 24; i++) {
            controller.sample(session: reading(i));
            await tester.pump();
          }
          expect(find.text('24.5 ms'), findsWidgets);
          final visibleBuilds = (rootBuilds, sessionBuilds, panelBuilds);
          for (var i = 0; i < 12; i++) {
            controller.sample(
              session: reading(24),
            ); // Identical values in new objects.
            await tester.pump();
          }
          final duplicatePanelBuilds = panelBuilds - visibleBuilds.$3;

          controller.sample(session: reading(24).copyWith(traversal: 'relay'));
          await tester.pump(const Duration(milliseconds: 120));
          expect(find.text('安全中转连接'), findsWidgets);
          Brightness brightness() => ShadTheme.of(
            tester.element(find.byType(SessionNetworkPanel)),
          ).brightness;
          expect(brightness(), Brightness.light);
          controller.cycleThemeMode();
          await tester.pump();
          await tester.pump(const Duration(milliseconds: 350));
          expect(brightness(), Brightness.dark);
          await tester.tapAt(const Offset(10, 10));
          await tester.pump(const Duration(milliseconds: 120));
          expect(find.byType(SessionNetworkPanel), findsNothing);
          expect(
            (visibleBuilds, duplicatePanelBuilds),
            ((0, 0, 12), 0),
          );
        }

        // Verify UU-style floating HUD is visible by default and isolates rebuilds.
        expect(find.byKey(const ValueKey('session-network-hud')), findsOneWidget);
        rootBuilds = sessionBuilds = 0;
        for (var i = 25; i <= 28; i++) {
          controller.sample(session: reading(i).copyWith(traversal: 'relay'));
          await tester.pump();
        }
        expect((rootBuilds, sessionBuilds), (0, 0));
        expect(
          find.text(mobile ? '29ms' : '28.5 ms'),
          findsOneWidget,
        );

        controller.sample(session: connected.copyWith(status: 'failed'));
        await tester.pump(const Duration(milliseconds: 120));
        expect(find.text('与 Peer 的连接已中断'), findsOneWidget);
        expect(find.text('重新连接'), findsOneWidget);
        // An explicit notice may arrive after the transport callback. Even
        // with an unchanged status, the failure panel must be retired.
        controller.sample(session: connected.copyWith(
          status: 'failed', hostDisconnected: true,
        ));
        await tester.pump(const Duration(milliseconds: 120));
        expect(find.text('对方已结束本次远程会话'), findsOneWidget);
        expect(find.text('重新连接'), findsNothing);
        expect(find.text('返回列表'), findsOneWidget);
        controller.sample();
        await tester.pump(const Duration(milliseconds: 120));
        expect(find.byType(ControlDeviceView), findsNothing);
        expect(
          find.byType(mobile ? MobileHomeShell : RemoteAssistPage),
          findsOneWidget,
        );
        await tester.pumpWidget(const SizedBox.shrink());
        await tester.pump(const Duration(milliseconds: 120));

        expect((idleRootBuilds, hiddenBuilds), (0, (0, 0, 0)));
      },
    );
  }
}

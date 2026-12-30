import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/host_update.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/session/host_update_screen.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const notice = (retryAfterMs: 1000, windowMs: 15000);
const connected = RemoteSessionState(
  remoteId: 'host',
  displayName: '983',
  status: 'connected',
  width: 1920,
  height: 1080,
  watchOnly: true,
  platform: 'windows',
);

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false);
  int retries = 0;
  int closes = 0;
  int tick = 0;
  void sample(RemoteSessionState row) {
    state = state.copyWith(
      activeSessionId: row.remoteId,
      sessionViewId: 73,
      snapshot: CoreSnapshot(
        stateVersion: ++tick,
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'macos', signalConnected: true),
        trustedDevices: const [
          TrustedDeviceEntry(
            deviceId: 'host',
            name: '983',
            source: 'manual',
            fingerprint: 'abc',
            publicKey: 'test',
          ),
        ],
        sessions: [row],
      ),
    );
  }

  @override
  Future<bool> retryActiveSession(
    RemoteSessionState expected, {
    String password = '',
    bool rememberPassword = false,
    bool? viewOnly,
  }) async {
    expect(expected.remoteId, 'host');
    expect(expected.watchOnly, isTrue);
    expect(password, isEmpty);
    expect(state.sessionViewId, 73);
    retries++;
    sample(connected.copyWith(status: 'connecting'));
    return true;
  }

  @override
  Future<void> disconnectActiveSession({
    bool keepVirtualDisplay = false,
  }) async {
    closes++;
  }
}

void main() {
  test('notice is bounded and valid for one host update', () {
    expect(hostUpdateNotice('update'), isNull);
    expect(
      hostUpdateNotice(<String, int>{
        'retry_after_ms': -1,
        'window_ms': 9000000,
      }),
      (retryAfterMs: 500, windowMs: 180000),
    );
    final session = RemoteSessionState.fromJson({
      'remote_id': 'host',
      'host_update': {'retry_after_ms': 1000, 'window_ms': 15000},
    });
    expect(session.copyWith(status: 'closed').hostUpdate, notice);
    expect(session.copyWith(clearHostUpdate: true).hostUpdate, isNull);
  });

  test(
    'bounded retry ignores duplicates and stops on explicit close, lock or rejection',
    () {
      final policy = HostUpdateRecovery(notice, 4);
      HostUpdateStep tick(
        int time, {
        bool connected = false,
        bool picture = false,
        bool auth = true,
        bool rejected = false,
        bool bye = false,
        int epoch = 4,
      }) => policy.poll(
        elapsedMs: time,
        epoch: epoch,
        connected: connected,
        connecting: false,
        hasPicture: picture,
        explicitlyClosed: bye,
        rejected: rejected,
        canAuthenticate: auth,
        mayRetry: true,
      );
      expect(tick(1100, connected: true, picture: true), HostUpdateStep.wait);
      expect(tick(1200), HostUpdateStep.retry);
      expect(tick(1300), HostUpdateStep.wait);
      expect(tick(2700), HostUpdateStep.retry);
      expect(tick(5500, epoch: 5), HostUpdateStep.stopped);
      expect(tick(5500, bye: true), HostUpdateStep.stopped);
      expect(tick(5500, auth: false), HostUpdateStep.needsLogin);
      expect(tick(5500, rejected: true), HostUpdateStep.needsLogin);
      expect(tick(5500, connected: true), HostUpdateStep.wait);
      expect(
        tick(5500, connected: true, picture: true),
        HostUpdateStep.resumed,
      );
      expect(tick(15000), HostUpdateStep.expired);
    },
  );

  test(
    'native row retiring between polls retains the LAN target and update signal',
    () {
      final session = RemoteSessionState.fromJson({
        'remote_id': 'lan/1',
        'status': 'connected',
        'lan_address': '192.0.2.10',
        'lan_port': 52888,
        'lan_device_id': 'host',
        'host_update': {'retry_after_ms': 1000, 'window_ms': 15000},
      });
      final state = FarlinkAppState(
        snapshot: CoreSnapshot(sessions: [session]),
        activeSessionId: 'lan/1',
        sessionViewId: 8,
      );
      final retired = state.withDesktopSnapshot(
        const CoreSnapshot(),
        userNavigated: true,
      );
      expect(retired.activeSession?.hostUpdate, notice);
      expect(retired.activeSession?.lanDeviceId, 'host');
      expect(retired.activeSession?.isConnected, isFalse);
      expect(retired.activeKeyboardSession, isNull);
      expect(retired.sessionViewId, 8);
    },
  );

  Future<_Controller> mount(WidgetTester tester) async {
    final ctrl = _Controller()..sample(connected);
    await tester.pumpWidget(
      ProviderScope(
        overrides: [
          farlinkControllerProvider.overrideWith((_) => ctrl),
          desktopFrameProvider.overrideWithValue(
            const ColoredBox(color: Color(0xff202024)),
          ),
        ],
        child: const ShadApp(home: ControlDeviceView()),
      ),
    );
    await tester.pump(const Duration(milliseconds: 100));
    return ctrl;
  }

  testWidgets(
    'host update survives transport close until a new picture arrives',
    (tester) async {
      final ctrl = await mount(tester);
      final original = tester.element(find.byType(ControlDeviceView));
      ctrl.sample(connected.copyWith(hostUpdate: notice));
      await tester.pump();
      expect(find.text('对端更新中'), findsOneWidget);
      ctrl.sample(connected.copyWith(hostUpdate: notice, status: 'closed'));
      await tester.pump(const Duration(milliseconds: 750));
      expect(ctrl.retries, 0);
      await tester.pump(const Duration(milliseconds: 300));
      await tester.pump();
      expect(ctrl.retries, 1);
      expect(find.text('正在重新连接'), findsOneWidget);
      ctrl.sample(connected.copyWith(width: 0, height: 0));
      await tester.pump(const Duration(milliseconds: 400));
      expect(find.byType(HostUpdateScreen), findsOneWidget);
      ctrl.sample(connected);
      await tester.pump(const Duration(milliseconds: 500));
      await tester.pump();
      expect(find.byType(HostUpdateScreen), findsNothing);
      expect(tester.element(find.byType(ControlDeviceView)), same(original));
      expect(ctrl.closes, 0);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'rejection takes precedence over saved trust, including pending retries',
    (tester) async {
      final ctrl = await mount(tester);
      ctrl.sample(connected.copyWith(status: 'disconnected'));
      await tester.pump();
      ctrl.sample(
        connected.copyWith(status: 'failed', credentialRejected: true),
      );
      await tester.pump(const Duration(seconds: 2));
      await tester.pump(const Duration(seconds: 12));
      expect(ctrl.retries, 0);
      expect(find.text('重新连接'), findsOneWidget);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'an installer cancelled without a disconnect restores the original stream',
    (tester) async {
      final ctrl = await mount(tester);
      ctrl.sample(connected.copyWith(hostUpdate: notice));
      await tester.pump();
      await tester.pump(const Duration(seconds: 10));
      expect(find.byType(HostUpdateScreen), findsOneWidget);
      ctrl.sample(connected);
      await tester.pump(const Duration(milliseconds: 350));
      await tester.pump();
      expect(find.byType(HostUpdateScreen), findsNothing);
      expect(ctrl.retries, 0);
      expect(ctrl.closes, 0);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets('ordinary dropped links reuse the active control window too', (
    tester,
  ) async {
    final ctrl = await mount(tester);
    ctrl.sample(connected.copyWith(status: 'disconnected'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 450));
    expect(ctrl.retries, 1);
    expect(ctrl.closes, 0);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets(
    'a real kick while updating permanently cancels pending retries',
    (tester) async {
      final ctrl = await mount(tester);
      ctrl.sample(connected.copyWith(hostUpdate: notice));
      await tester.pump();
      ctrl.sample(connected.copyWith(hostDisconnected: true, status: 'closed'));
      await tester.pump(const Duration(seconds: 2));
      await tester.pump(const Duration(seconds: 3));
      expect(ctrl.retries, 0);
      expect(find.byType(HostUpdateScreen), findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );
}

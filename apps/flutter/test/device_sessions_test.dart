import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/incoming_session.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/device_sessions.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _entry = DeviceEntry(
  id: 'D2',
  displayName: 'Desktop',
  lanAddress: '10.1.2.3',
);
const _session = RemoteSessionState(
  remoteId: 'lan/route',
  displayName: 'Desktop',
  status: 'connected',
  lanDeviceId: 'D2',
  elapsedSeconds: 71,
  connectionDetail: 'LAN',
);
const _connected = FarlinkAppState(
  activeSessionId: 'lan/route',
  sessionViewId: 31,
  snapshot: CoreSnapshot(
    local: LocalDeviceState(hostName: 'Viewer'),
    sessions: [_session],
  ),
);

class _Fixture extends FarlinkController {
  _Fixture(FarlinkAppState value) : super(autoStartCore: false) {
    state = value;
  }
  final requests = <bool>[];

  @override
  Future<void> showSessionWindow(
    DeviceEntry device, {
    bool disconnect = false,
  }) async {
    requests.add(disconnect);
  }
}

void main() {
  test(
    'Matching needs an interactive session and a stable ID or exact endpoint',
    () {
      expect(_connected.windowForDevice(_entry), same(_session));
      final background = _connected.copyWith(clearSessionViewId: true);
      expect(background.windowForDevice(_entry), isNull);
      const direct = RemoteSessionState(
        remoteId: 'lan/route',
        displayName: 'Desktop',
        status: 'connected',
        lanAddress: '10.1.2.3',
        lanPort: 52888,
      );
      expect(
        _connected
            .copyWith(snapshot: const CoreSnapshot(sessions: [direct]))
            .windowForDevice(_entry),
        same(direct),
      );
      expect(
        _connected
            .copyWith(
              snapshot: const CoreSnapshot(
                sessions: [
                  RemoteSessionState(
                    remoteId: 'lan/route',
                    displayName: 'Desktop',
                    status: 'connected',
                    lanDeviceId: 'Other',
                    lanAddress: '10.1.2.3',
                    lanPort: 52888,
                  ),
                ],
              ),
            )
            .windowForDevice(_entry),
        isNull,
      );
    },
  );

  testWidgets(
    'Connected preview restores or closes the original window without a second connection',
    (tester) async {
      final ctrl = _Fixture(_connected);
      void unexpected() => fail('Unexpected action');
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            home: DeviceHomePage(
              device: _entry,
              onEnterDesktop: unexpected,
              onWatchMode: unexpected,
              onFileTransfer: unexpected,
              onPortForward: unexpected,
              onOpenMoreTools: unexpected,
              onAddQuickLaunch: unexpected,
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();
      expect(find.text('已建立远程连接'), findsOneWidget);
      expect(find.text('本机正在控制此电脑'), findsOneWidget);
      expect(find.text('Viewer'), findsNothing);
      await tester.tap(find.text('被控中'));
      await tester.pumpAndSettle();
      expect(find.text('Viewer'), findsOneWidget);
      expect(find.text('本机'), findsOneWidget);
      expect(find.text('00:01:11'), findsOneWidget);
      await tester.tap(find.text('显示远控窗口'));
      await tester.tap(find.text('断开远控'));
      await tester.tap(find.text('断开所有远控'));
      expect(ctrl.requests, [false, true, true]);
      await tester.tap(find.text('被控中'));
      await tester.pumpAndSettle();
      expect(find.text('Viewer'), findsNothing);
      await tester.pumpWidget(const SizedBox());
    },
  );

  testWidgets('Incoming data-only grants stay out of the local control card', (
    tester,
  ) async {
    final ctrl = _Fixture(
      FarlinkAppState(
        snapshot: CoreSnapshot(
          incomingSessions: [
            for (final files in [true, false])
              IncomingSession(
                remoteId: 'peer',
                ticket: files ? 1 : 2,
                displayName: files ? 'Files' : 'Viewer',
                startedAt: DateTime(2026),
                elapsed: Duration.zero,
                canDisconnect: true,
                dataOnly: files,
              ),
          ],
        ),
      ),
    );
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: const Center(child: DeviceSessions()),
        ),
      ),
    );
    await tester.pumpAndSettle();
    expect(find.text('Files'), findsNothing);
    expect(find.text('Viewer'), findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });
}

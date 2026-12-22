import 'package:farlink_app/core/app_access_lock.dart';
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/incoming_session.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

IncomingSession _session(String id, int ticket) => IncomingSession(
  remoteId: id,
  ticket: ticket,
  displayName: '设备 $id',
  startedAt: DateTime(2026, 1, 1, 10, 30),
  elapsed: const Duration(seconds: 95),
  canDisconnect: true,
);

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false);
  final attempts = <(String, int)>[];
  final uiAvailability = <bool>[];
  final confirmationDecisions = <(String, int, bool)>[];
  void publish(
    List<IncomingSession> rows, {
    List<IncomingConfirmationRequest> confirmations = const [],
    bool locked = false,
  }) {
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        appLock: locked
            ? const AppLockState(
                enabled: true,
                locked: true,
                idleMinutes: 15,
                lockOnStart: false,
                storageError: false,
              )
            : null,
        incomingSessions: rows,
        incomingConfirmationRequests: confirmations,
      ),
    );
  }

  @override
  bool disconnectIncoming(String id, int ticket) {
    attempts.add((id, ticket));
    return super.disconnectIncoming(id, ticket);
  }

  @override
  Map<String, dynamic>? sendIncomingConfirmationUiRequest(bool enabled) {
    uiAvailability.add(enabled);
    return const {'ok': true};
  }

  @override
  Map<String, dynamic>? sendIncomingConfirmationDecision(
    String remoteId,
    int ticket, {
    required bool allow,
  }) {
    confirmationDecisions.add((remoteId, ticket, allow));
    return const {'ok': true};
  }
}

void main() {
  test('unknown core data does not expose a disconnect target', () {
    expect(CoreSnapshot.fromJsonString('{}').incomingSessions, isEmpty);
    expect(CoreSnapshot.fromJsonString('{}').incomingConfirmationRequests, isEmpty);
    expect(
      IncomingSession.decode([
        {'remote_id': 'a', 'ticket': 0},
        'bad',
      ]),
      isEmpty,
    );
    expect(
      IncomingConfirmationRequest.decode([
        {'remote_id': 'a', 'ticket': 0},
        'bad',
        {'remote_id': 'R1', 'ticket': 7, 'display_name': 'Alice', 'lan': true, 'remaining_seconds': 24},
      ]),
      hasLength(1),
    );
  });

  testWidgets(
    'bulk confirmation is scoped to the sessions seen at click time',
    (tester) async {
      tester.view.physicalSize = const Size(1050, 780);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final ctrl = _Controller()
        ..publish([_session('A', 10), _session('B', 20)]);
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      await tester.tap(find.text('本机被控中 · 2'));
      await tester.pumpAndSettle();
      expect(find.text('设备 A'), findsOneWidget);
      expect(find.textContaining('00:01:35'), findsNWidgets(2));
      await tester.tap(find.text('断开远控').first);
      await tester.pumpAndSettle();
      await tester.tap(find.text('取消'));
      await tester.pumpAndSettle();
      expect(ctrl.attempts, isEmpty);
      await tester.tap(find.text('断开所有远控'));
      await tester.pumpAndSettle();
      ctrl.publish([_session('A', 11), _session('C', 30)]);
      await tester.pumpAndSettle();
      await tester.tap(find.text('确认断开'));
      await tester.pumpAndSettle();
      expect(ctrl.attempts, [('A', 10), ('B', 20)]);
      expect(find.text('设备 A'), findsOneWidget);
      expect(find.text('设备 C'), findsOneWidget);
      expect(find.text('所有连接已结束'), findsNothing);
      ctrl.publish([]);
      await tester.pumpAndSettle();
      expect(find.text('所有连接已结束'), findsOneWidget);
      expect(find.text('断开所有远控'), findsNothing);
    },
  );

  testWidgets(
    'incoming confirmation prompt reports UI lifecycle and scopes allow/deny by ticket',
    (tester) async {
      tester.view.physicalSize = const Size(1050, 780);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      final ctrl = _Controller()
        ..publish(
          const [],
          confirmations: const [
            IncomingConfirmationRequest(
              remoteId: 'lan/10.0.0.5',
              ticket: 42,
              displayName: 'Studio Mac',
              lan: true,
              remainingSeconds: 25,
            ),
          ],
        );
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      expect(ctrl.uiAvailability, [true]);
      expect(find.textContaining('Studio Mac (lan/10.0.0.5)'), findsOneWidget);
      expect(find.textContaining('局域网直连请求接入本机桌面 · 剩余 25 秒'), findsOneWidget);

      await tester.tap(find.text('允许'));
      await tester.pumpAndSettle();
      expect(ctrl.confirmationDecisions, [('lan/10.0.0.5', 42, true)]);

      ctrl.publish(
        const [],
        confirmations: const [
          IncomingConfirmationRequest(
            remoteId: 'peer-99',
            ticket: 43,
            displayName: 'peer-99',
            lan: false,
            remainingSeconds: 18,
          ),
        ],
      );
      await tester.pumpAndSettle();
      await tester.tap(find.text('拒绝'));
      await tester.pumpAndSettle();
      expect(ctrl.confirmationDecisions.last, ('peer-99', 43, false));

      ctrl.publish(const [], locked: true);
      await tester.pumpAndSettle();
      expect(ctrl.uiAvailability.last, isFalse);
      expect(find.text('Farlink 已锁定'), findsOneWidget);
    },
  );
}

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/incoming_session.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/split_home/windows_incoming_sessions.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

IncomingSession _row(
  String id,
  int ticket, {
  bool data = false,
  bool allowed = true,
}) => IncomingSession(
  remoteId: id,
  ticket: ticket,
  displayName: '来源 $id',
  elapsed: Duration(seconds: ticket),
  startedAt: DateTime(2026, 12, 23, 12, 20),
  canDisconnect: allowed,
  dataOnly: data,
  connectionDetail: id.startsWith('lan/') ? 'LAN' : '',
);

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false, persistLocalUiPrefs: false);
  final requests = <(String, int)>[];
  void publish(List<IncomingSession> rows) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'windows'),
        account: const AccountState(
          signedIn: true,
          devices: [
            AccountDeviceEntry(
              deviceId: 'mac',
              name: 'MacBook Pro',
              platform: 'macos',
              publicKey: 'example',
              online: true,
              lastSeen: 1,
            ),
          ],
        ),
        incomingSessions: rows,
      ),
    );
  }

  @override
  bool disconnectIncoming(String id, int ticket) {
    requests.add((id, ticket));
    return true;
  }
}

final _card = find.byKey(const ValueKey('windows-incoming-card'));
final _details = find.byType(WindowsIncomingPage);

Future<_Controller> _mount(
  WidgetTester tester,
  List<IncomingSession> rows, {
  Size size = const Size(920, 680),
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
  final controller = _Controller()..publish(rows);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((ref) => controller)],
      child: const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
  return controller;
}

Future<void> _tap(WidgetTester tester, Finder button) async {
  await tester.tap(button);
  await tester.pumpAndSettle();
}

void main() {
  const windows = TargetPlatformVariant({TargetPlatform.windows});
  testWidgets(
    'Windows host card tracks control sessions and restores the previous page',
    (tester) async {
      final files = _row('files', 99, data: true);
      final ctrl = await _mount(tester, [files]);
      expect(_card, findsNothing);
      await _tap(tester, find.text('设置'));
      await _tap(tester, find.text('网络'));
      ctrl.publish([files, _row('mac', 32)]);
      await tester.pumpAndSettle();
      expect(tester.getRect(_card), const Rect.fromLTWH(6, 54, 228, 88));
      expect(find.textContaining('当前有 1 台'), findsOneWidget);
      await _tap(tester, _card);
      expect(tester.getTopLeft(_details), const Offset(0, 48));
      expect(find.text('本账号设备'), findsOneWidget);
      expect(find.text('来源 files'), findsNothing);
      expect(find.text('00:00:32'), findsNWidgets(2));
      expect(
        find.descendant(
          of: _details,
          matching: find.byWidgetPredicate(
            (w) => w is HomeIcon && w.glyph == HomeGlyph.macosLarge,
          ),
        ),
        findsOneWidget,
      );
      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pumpAndSettle();
      expect(_details, findsNothing);
      expect(find.text('代理设置').hitTestable(), findsOneWidget);
      await _tap(tester, _card);
      await _tap(tester, find.text('断开远控'));
      await _tap(tester, find.text('取消'));
      expect(ctrl.requests, isEmpty);
      ctrl.publish([files]);
      await tester.pumpAndSettle();
      expect(_card, findsNothing);
      expect(_details, findsNothing);
      expect(find.text('代理设置').hitTestable(), findsOneWidget);
    },
    variant: windows,
  );
  testWidgets(
    'Windows disconnect confirmation never targets new tickets or transfers',
    (tester) async {
      final ctrl = await _mount(tester, [
        _row('mac', 42),
        _row('lan/foo', 43),
        _row('files', 44, data: true),
      ]);
      await _tap(tester, _card);
      expect(find.text('局域网直连'), findsOneWidget);
      expect(find.text('其他设备'), findsOneWidget);
      await _tap(tester, find.text('断开所有远控'));
      ctrl.publish([_row('mac', 50), _row('new', 66)]);
      await tester.pumpAndSettle();
      await _tap(tester, find.text('确认断开'));
      expect(ctrl.requests, [('mac', 42), ('lan/foo', 43)]);
      await _tap(tester, find.text('断开远控').first);
      await _tap(tester, find.text('确认断开'));
      expect(ctrl.requests.last, ('mac', 50));
    },
    variant: windows,
  );
  testWidgets(
    'Windows compact host panel scrolls and respects non-disconnectable sessions',
    (tester) async {
      await _mount(tester, [
        for (int i = 1; i <= 10; i++) _row('viewer-$i', i, allowed: i != 1),
      ], size: const Size(780, 560));
      await _tap(tester, _card);
      final endAll = find.widgetWithText(ShadButton, '断开所有远控');
      expect(tester.widget<ShadButton>(endAll).enabled, isFalse);
      expect(
        tester
            .widget<ShadButton>(find.widgetWithText(ShadButton, '断开远控').first)
            .enabled,
        isFalse,
      );
      await tester.drag(
        find.descendant(of: _details, matching: find.byType(ListView)),
        const Offset(0, -660),
      );
      await tester.pumpAndSettle();
      expect(find.text('来源 viewer-10').hitTestable(), findsOneWidget);
      expect(tester.takeException(), isNull);
    },
    variant: windows,
  );
}

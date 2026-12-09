import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/status_detail_popover.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

CoreSnapshot _snapshot({
  Object? report,
  bool includeReport = true,
  String platform = 'windows',
}) => CoreSnapshot.fromJsonString(
  jsonEncode({
    'abi_version': 2,
    'local': {
      'platform': platform,
      'lan_available': true,
      'lan_address': '2001:db8::4',
      'lan_port': 52888,
      'allow_remote_assist': true,
      if (includeReport) 'lan_listening': report,
    },
    'devices': [
      {'id': 'synthetic-online-device', 'online': true},
    ],
    'sessions': [
      {'remote_id': 'synthetic-outbound', 'status': 'connected'},
    ],
  }),
);

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false);

  void publish(CoreSnapshot snapshot) {
    state = state.copyWith(snapshot: snapshot);
  }
}

void main() {
  test('listener report is optional without changing the legacy getter', () {
    for (final input in [null, 'true', 1, false, true]) {
      final snapshot = _snapshot(report: input);
      expect(snapshot.local.reportedLanListening, input is bool ? input : null);
      expect(snapshot.local.lanListening, input == true);
      expect(snapshot.local.allowRemoteAssist, isTrue);
      expect(snapshot.sessions.single.isConnected, isTrue);
    }
    expect(_snapshot(includeReport: false).local.reportedLanListening, isNull);
  });

  testWidgets(
    'LAN listener has distinct listening, stopped and unknown states',
    (tester) async {
      final controller = _Controller()..publish(_snapshot(report: true));
      await tester.pumpWidget(
        ProviderScope(
          overrides: [
            farlinkControllerProvider.overrideWith((_) => controller),
          ],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            home: Center(
              child: StatusDetailPopover(onOpenTrusted: () {}, onClose: () {}),
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();
      expect(find.text('局域网监听'), findsOneWidget);
      expect(find.text('监听中'), findsOneWidget);
      expect(find.textContaining('2001:db8'), findsNothing);
      expect(find.textContaining('52888'), findsNothing);

      controller.publish(_snapshot(report: false));
      await tester.pumpAndSettle();
      expect(find.text('未监听'), findsOneWidget);
      expect(find.text('监听中'), findsNothing);

      for (final unknown in [
        _snapshot(includeReport: false),
        _snapshot(report: 'unexpected'),
        _snapshot(report: true, platform: 'android'),
        const CoreSnapshot(
          coreLoaded: false,
          local: LocalDeviceState(lanListening: true),
        ),
      ]) {
        controller.publish(unknown);
        await tester.pumpAndSettle();
        expect(find.text('未报告'), findsOneWidget);
        expect(find.text('未监听'), findsNothing);
        expect(find.text('监听中'), findsNothing);
      }
    },
  );
}

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/dialogs/connect_dialogs.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

class _ConnectSpyController extends FarlinkController {
  _ConnectSpyController(FarlinkAppState initial) : super(autoStartCore: false) {
    state = initial;
  }

  final idAttempts = <({String remoteId, String password, bool viewOnly})>[];

  @override
  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    idAttempts.add((
      remoteId: remoteId,
      password: password,
      viewOnly: viewOnly,
    ));
  }
}

FarlinkAppState _signedInAccountState() => const FarlinkAppState(
  selectedDeviceId: '777888999',
  snapshot: CoreSnapshot(
    coreLoaded: true,
    local: LocalDeviceState(
      deviceId: '111222333',
      password: 'LocalPassword1',
      platform: 'macos',
      signalConnected: true,
      signalStatus: 'connected',
      allowRemoteAssist: true,
      allowSameAccountControl: true,
      sameAccountControlEffective: true,
    ),
    account: AccountState(
      signedIn: true,
      username: 'test2',
      devices: [
        AccountDeviceEntry(
          deviceId: '777888999',
          name: 'Workstation-Win',
          platform: 'windows',
          publicKey: 'aa11bb22',
          online: true,
          presenceKnown: true,
          lastSeen: 1700000000,
        ),
      ],
    ),
  ),
);

void main() {
  testWidgets(
    'Quick-connecting a same-account device ID skips password dialog',
    (tester) async {
      tester.view.physicalSize = const Size(1280, 820);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);

      final ctrl = _ConnectSpyController(_signedInAccountState());
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();

      await tester.tap(find.text('开始协助'));
      await tester.pumpAndSettle();

      final input = find.byType(EditableText).first;
      await tester.enterText(input, '777 888 999');
      await tester.pump();
      await tester.tap(find.text('连接').last);
      await tester.pumpAndSettle();

      expect(find.byType(ConnectPasswordDialog), findsNothing);
      expect(ctrl.idAttempts, [
        (remoteId: '777888999', password: '', viewOnly: false),
      ]);
    },
  );

  testWidgets(
    'Quick-connecting an unknown device ID still prompts for password',
    (tester) async {
      tester.view.physicalSize = const Size(1280, 820);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);

      final ctrl = _ConnectSpyController(_signedInAccountState());
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();

      await tester.tap(find.text('开始协助'));
      await tester.pumpAndSettle();

      final input = find.byType(EditableText).first;
      await tester.enterText(input, '999 000 111');
      await tester.pump();
      await tester.tap(find.text('连接').last);
      await tester.pumpAndSettle();

      expect(find.byType(ConnectPasswordDialog), findsOneWidget);
      expect(ctrl.idAttempts, isEmpty);
    },
  );
}

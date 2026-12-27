import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/dialogs/connect_dialogs.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

class _Spy extends FarlinkController {
  _Spy(String platform, {bool known = true, String localAddress = ''})
    : super(autoStartCore: false, persistLocalUiPrefs: false) {
    state = FarlinkAppState(
      section: HomeSection.remoteAssist,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: platform,
          deviceId: '555333111',
          lanAddress: localAddress,
        ),
        devices: known
            ? const [
                DeviceEntry(
                  id: '123456789',
                  displayName: 'Controller',
                  autoPaired: true,
                ),
                DeviceEntry(
                  id: 'saved-lan',
                  displayName: 'Local computer',
                  lan: true,
                  lanAddress: '192.0.2.3',
                  lanPort: 5000,
                  lanDeviceId: 'known',
                  hasSavedPassword: true,
                ),
              ]
            : const [],
      ),
    );
  }

  final ids = <String>[];
  final direct = <(String, int, String, bool, bool, String)>[];

  @override
  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    ids.add(remoteId);
  }

  @override
  Future<void> connectLan({
    required String address,
    required int port,
    required String password,
    bool rememberPassword = false,
    String savedDeviceId = '',
    bool viewOnly = false,
  }) async {
    direct.add((
      address,
      port,
      password,
      rememberPassword,
      viewOnly,
      savedDeviceId,
    ));
  }

  void reject(String address) {
    state = state.copyWith(
      pendingError: ConnectErrorReport.forFailure(
        targetId: address,
        credentialRejected: true,
        signalConnected: false,
        isLan: true,
      ),
    );
  }
}

const _mobile = TargetPlatformVariant({
  TargetPlatform.android,
  TargetPlatform.iOS,
});
const _desktop = TargetPlatformVariant({
  TargetPlatform.windows,
  TargetPlatform.macOS,
  TargetPlatform.linux,
});

Future<void> _tap(WidgetTester tester, String label) async {
  final target = find.text(label).last;
  await tester.ensureVisible(target);
  await tester.tap(target);
  await tester.pumpAndSettle();
}

Future<_Spy> _open(
  WidgetTester tester, {
  bool known = true,
  String localAddress = '',
}) async {
  final mobile = _mobile.values.contains(defaultTargetPlatform);
  final ctrl = _Spy(
    defaultTargetPlatform.name.toLowerCase(),
    known: known,
    localAddress: localAddress,
  );
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = mobile
      ? const Size(390, 844)
      : const Size(1024, 740);
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
  if (mobile) {
    expect(find.text('局域网直连'), findsNothing);
    await _tap(tester, known ? '远程协助' : '前往远程协助');
  }
  expect(find.text('IP 直连'), findsNothing);
  expect(find.text('伙伴的设备 ID 或 IP 地址'), findsOneWidget);
  final field = tester.widget<EditableText>(find.byType(EditableText));
  expect(field.keyboardType, TextInputType.url);
  expect(field.autocorrect, isFalse);
  return ctrl;
}

void main() {
  testWidgets(
    'The same field dispatches IDs and exact saved endpoints without signaling',
    (tester) async {
      final ctrl = await _open(tester);
      final start = _mobile.values.contains(defaultTargetPlatform)
          ? '开始远控'
          : '连接';
      final input = find.byType(EditableText);
      await tester.enterText(input, '123 456 789');
      await tester.pump();
      await _tap(tester, start);
      expect(ctrl.ids, ['123456789']);
      expect(ctrl.direct, isEmpty);
      await tester.enterText(input, '192.0.2.3：5000');
      await tester.pump();
      await _tap(tester, start);
      expect(ctrl.direct, [('192.0.2.3', 5000, '', true, false, 'known')]);
      await tester.enterText(input, '192.0.2.3');
      await tester.pump();
      await _tap(tester, start);
      expect(find.textContaining('192.0.2.3:52888'), findsOneWidget);
      expect(find.text('输入局域网直连密码'), findsOneWidget);
      await _tap(tester, '取消');
      expect(ctrl.direct, hasLength(1));
      expect(ctrl.ids, hasLength(1));
      await tester.pumpWidget(const SizedBox());
    },
    variant: TargetPlatformVariant({..._mobile.values, ..._desktop.values}),
  );

  testWidgets(
    'Mobile keyboard submits IPv6 to the password page and honors view-only',
    (tester) async {
      final ctrl = await _open(tester, known: false);
      await tester.enterText(find.byType(EditableText), '[2001:db8::4]：54000');
      await tester.testTextInput.receiveAction(TextInputAction.go);
      await tester.pumpAndSettle();
      expect(find.text('目标设备：[2001:db8::4]:54000'), findsOneWidget);
      expect(find.byType(ConnectPasswordDialog), findsNothing);
      await tester.enterText(find.byType(EditableText).last, 'demo-password');
      await _tap(tester, '记住直连密码');
      await _tap(tester, '仅观看模式（不发送控制输入）');
      await _tap(tester, '立即连接');
      expect(ctrl.direct, [
        ('2001:db8::4', 54000, 'demo-password', false, true, ''),
      ]);
      expect(ctrl.ids, isEmpty);
      await _tap(tester, '我的');
      expect(find.text('局域网直连'), findsNothing);
      await tester.pumpWidget(const SizedBox());
    },
    variant: _mobile,
  );

  testWidgets(
    'A long local IPv6 endpoint fits and copies back to the partner field',
    (tester) async {
      const address = '2001:0db8:aaaa:bbbb:cccc:dddd:eeee:ffff';
      const full = '[$address]:52888';
      final ctrl = await _open(tester, localAddress: address);
      tester.view.physicalSize = const Size(820, 700);
      await tester.pumpAndSettle();
      String? copied;
      final channel = tester.binding.defaultBinaryMessenger;
      channel.setMockMethodCallHandler(SystemChannels.platform, (call) async {
        if (call.method == 'Clipboard.setData') {
          copied = (call.arguments as Map)['text'] as String;
        }
        return null;
      });
      addTearDown(
        () => channel.setMockMethodCallHandler(SystemChannels.platform, null),
      );
      await _tap(tester, full);
      expect(copied, full);
      await tester.enterText(find.byType(EditableText), copied!);
      await tester.pump();
      await _tap(tester, '连接');
      expect(find.text('连接到 $full'), findsOneWidget);
      await _tap(tester, '取消');
      expect(ctrl.ids, isEmpty);
      expect(ctrl.direct, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
    variant: _desktop,
  );

  testWidgets(
    'A rejected LAN password retries the same address without the saved credentials',
    (tester) async {
      final ctrl = await _open(tester);
      ctrl.reject('192.0.2.3:5000');
      await tester.pumpAndSettle();
      await _tap(tester, '重新输入密码');
      expect(find.text('连接到 192.0.2.3:5000'), findsOneWidget);
      expect(ctrl.direct, isEmpty);
      await tester.enterText(find.byType(EditableText).last, 'updated');
      await _tap(tester, '连接');
      expect(ctrl.direct, [('192.0.2.3', 5000, 'updated', true, false, '')]);
      expect(ctrl.ids, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
    variant: _desktop,
  );
}

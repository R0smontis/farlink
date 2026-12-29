import 'dart:convert';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/mobile_account_client.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/account_trusted_settings_dialogs.dart';
import 'package:farlink_app/ui/split_home/split_home_shell.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _notice = '账号操作出现过错误，设备列表可能未更新。';
const _opaqueError = 'synthetic opaque error detail';

CoreSnapshot _snapshot({
  bool signedIn = true,
  bool includeError = true,
  Object? error,
  bool includeDevice = true,
}) => CoreSnapshot.fromJsonString(
  jsonEncode({
    'abi_version': 2,
    'local': {'platform': 'ios'},
    'account': {
      'signed_in': signedIn,
      'username': '示例账号',
      if (includeError) 'error': error,
      'devices': [
        if (includeDevice) {'device_id': 'fixture', 'name': '示例设备'},
      ],
    },
  }),
);

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false);

  void publish(CoreSnapshot snapshot) {
    state = state.copyWith(snapshot: snapshot);
  }
}

Future<_Controller> _mount(WidgetTester tester, CoreSnapshot snapshot) async {
  final controller = _Controller()..publish(snapshot);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const SplitHomeShell(),
      ),
    ),
  );
  await tester.pumpAndSettle();
  await tester.tap(find.text('我的').last);
  await tester.pumpAndSettle();
  if (!snapshot.account.signedIn) {
    await tester.tap(find.text('点击登录账号'));
    await tester.pumpAndSettle();
  }
  return controller;
}

void main() {
  test('mobile version sync preserves device metadata and skips unchanged builds', () {
    MobileAccountSession session(String raw) => MobileAccountSession(
      host: 'test',
      port: 9099,
      username: 'test',
      accessToken: '',
      refreshToken: '',
      devices: [
        AccountDeviceEntry.fromJson({'device_id': 'self', 'device_info_json': raw}),
      ],
    );
    const version = '1.8.1-pre.108.10';
    final current = session('{"app_version":"1.8.1-pre.108.9","os_version":"iOS"}');
    final patch = current.versionPatch('self', version)!;
    expect(jsonDecode(patch), {'app_version': version, 'os_version': 'iOS'});
    expect(session(patch).versionPatch('self', version), isNull);
    expect(current.versionPatch('missing', version), isNull);
    expect(current.versionPatch('self', ''), isNull);
    expect(session('bad json').versionPatch('self', version), isNull);
    expect(session('').versionPatch('self', version), '{"app_version":"$version"}');
  });

  test(
    'account error is optional and malformed values preserve the device row',
    () {
      for (final value in [
        null,
        false,
        1,
        {'opaque': true},
      ]) {
        final account = _snapshot(error: value).account;
        expect(account.signedIn, isTrue);
        expect(account.error, isEmpty);
        expect(account.devices.single.name, '示例设备');
      }
      expect(_snapshot(includeError: false).account.error, isEmpty);
    },
  );

  testWidgets('signed-in error notice is generic and follows the snapshot', (
    tester,
  ) async {
    final controller = await _mount(tester, _snapshot(includeError: false));
    expect(find.text('示例账号'), findsOneWidget);
    expect(find.byType(AccountLoginDialog), findsNothing);
    expect(find.text('账号设备 (1)'), findsNothing);
    expect(find.textContaining('已同步设备'), findsNothing);
    expect(find.text(_notice), findsNothing);

    controller.publish(_snapshot(error: _opaqueError));
    await tester.pumpAndSettle();
    expect(find.text(_notice), findsOneWidget);
    expect(find.text(_opaqueError), findsNothing);
    expect(find.text('示例账号'), findsOneWidget);
    expect(find.text('立即同步'), findsOneWidget);

    controller.publish(_snapshot(error: 42));
    await tester.pumpAndSettle();
    expect(find.text(_notice), findsNothing);
    expect(find.text('示例账号'), findsOneWidget);

    controller.publish(_snapshot(error: _opaqueError, includeDevice: false));
    await tester.pumpAndSettle();
    expect(find.text(_notice), findsOneWidget);
    expect(find.text('暂无账号设备'), findsNothing);
    expect(find.text('立即同步'), findsOneWidget);
    controller.publish(_snapshot(error: ''));
    await tester.pumpAndSettle();
    expect(find.text(_notice), findsNothing);
    expect(find.text('示例账号'), findsOneWidget);
  });

  testWidgets('signed-out view retains its existing error presentation', (
    tester,
  ) async {
    await _mount(
      tester,
      _snapshot(signedIn: false, error: '登录提示示例', includeDevice: false),
    );
    expect(find.text('登录账号'), findsOneWidget);
    expect(find.text('登录提示示例'), findsOneWidget);
    expect(find.text(_notice), findsNothing);
    expect(find.textContaining('账号设备'), findsNothing);
    await tester.pumpWidget(const SizedBox());
  });
}

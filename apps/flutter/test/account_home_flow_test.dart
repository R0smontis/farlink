import 'package:farlink_app/core/app_access_lock.dart';
import 'package:farlink_app/core/connection_history.dart';
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/connection_history_page.dart';
import 'package:farlink_app/ui/dialogs/account_trusted_settings_dialogs.dart';
import 'package:farlink_app/ui/split_home/split_home_shell.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _phones = TargetPlatformVariant({
  TargetPlatform.android,
  TargetPlatform.iOS,
});
const _all = TargetPlatformVariant({
  TargetPlatform.android,
  TargetPlatform.iOS,
  TargetPlatform.windows,
  TargetPlatform.linux,
  TargetPlatform.macOS,
});

CoreSnapshot _snapshot({
  String username = 'alice',
  String host = 'one.example',
  int port = 9099,
  String key = 'peer-key',
  bool member = true,
  bool busy = false,
  bool locked = false,
  bool totp = false,
}) => CoreSnapshot(
  coreLoaded: true,
  local: LocalDeviceState(
    deviceId: 'self',
    hostName: 'Local',
    platform: defaultTargetPlatform.name.toLowerCase(),
    serverHost: host,
    serverPort: port,
  ),
  appLock: locked
      ? const AppLockState(
          enabled: true,
          locked: true,
          idleMinutes: 5,
          lockOnStart: false,
          storageError: false,
        )
      : null,
  account: AccountState(
    signedIn: username.isNotEmpty,
    username: username,
    serverHost: host,
    serverPort: port,
    busy: busy,
    totpRequired: totp,
    errorCode: totp ? 'totp_required' : '',
    devices: [
      if (member && username.isNotEmpty)
        AccountDeviceEntry.fromJson({
          'device_id': 'peer',
          'name': 'Office',
          'platform': 'windows',
          'public_key': key,
        }),
    ],
  ),
  // A cached device alone must never authorize an account operation.
  devices: const [
    DeviceEntry(
      id: 'peer',
      displayName: 'Office',
      platform: 'windows',
      fromAccount: true,
    ),
  ],
);

class _Controller extends FarlinkController {
  _Controller(CoreSnapshot snapshot)
    : super(autoStartCore: false, persistLocalUiPrefs: false) {
    state = FarlinkAppState(snapshot: snapshot);
  }

  void publish(CoreSnapshot snapshot) =>
      state = state.copyWith(snapshot: snapshot);
  ToastMessage? get toast => state.latestToast;
  final calls = <String>[];

  @override
  void accountLogin(String username, String password, String totp) {
    calls.add('login $username $password $totp');
  }

  @override
  void accountRegister(String invite, String username, String password) {
    calls.add('register $invite $username $password');
    publish(_snapshot(username: '', busy: true));
  }

  @override
  void accountSync() => calls.add('sync');

  @override
  void accountLogout() {
    calls.add('logout');
    publish(_snapshot(username: ''));
  }

  @override
  void accountRevokeDevice(String deviceId) => calls.add('revoke $deviceId');

  @override
  void deleteDevice(String remoteId) => calls.add('delete $remoteId');
}

Future<_Controller> _pump(
  WidgetTester tester, {
  CoreSnapshot? snapshot,
  bool history = false,
}) async {
  final initial = snapshot ?? _snapshot();
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = switch (initial.local.platform) {
    'android' => const Size(320, 680),
    'ios' => const Size(390, 844),
    // The compact shell gives all platforms the same All Devices entry
    // while the device dialogs and confirmation routes remain platform-specific.
    _ => const Size(680, 760),
  };
  addTearDown(tester.view.reset);
  final controller = _Controller(initial);
  if (history) addTearDown(ConnectionHistory.dispose);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: Consumer(
        builder: (context, ref, _) {
          if (history) {
            ConnectionHistory.attach(
              ref,
              preview: true,
              platform: defaultTargetPlatform,
            );
          }
          return ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            home: const SplitHomeShell(),
          );
        },
      ),
    ),
  );
  await tester.pumpAndSettle();
  return controller;
}

Future<void> _tap(WidgetTester tester, String label) async {
  await tester.tap(find.text(label).last);
  await tester.pumpAndSettle();
}

bool _enabled(WidgetTester tester, String label) =>
    tester.widget<ShadButton>(find.widgetWithText(ShadButton, label)).enabled;

Future<void> _details(WidgetTester tester, {bool local = false}) async {
  if (defaultTargetPlatform == TargetPlatform.android) {
    await tester.longPress(find.text(local ? 'Local' : 'Office'));
  } else {
    final buttons = find.byKey(const ValueKey('device-info-button'));
    await tester.tap(local ? buttons.first : buttons.last);
  }
  await tester.pumpAndSettle();
}

void main() {
  testWidgets(
    'Mine opens history, syncs and confirms logout for the same account',
    (tester) async {
      final ctrl = await _pump(tester, history: true);
      await _tap(tester, '我的');
      expect(find.text('账号与同步'), findsNothing);
      expect(find.text('账号管理'), findsNothing);
      expect(find.byIcon(LucideIcons.history), findsOneWidget);
      await _tap(tester, '连接记录');
      expect(find.byType(ConnectionHistoryPage), findsOneWidget);
      await tester.binding.handlePopRoute();
      await tester.pumpAndSettle();
      expect(find.byType(ConnectionHistoryPage), findsNothing);
      await _tap(tester, 'alice');
      expect(find.byType(AccountLoginDialog), findsNothing);
      await _tap(tester, '立即同步');
      expect(ctrl.calls, ['sync']);
      ctrl.publish(_snapshot(busy: true));
      await tester.pumpAndSettle();
      expect(_enabled(tester, '同步中…'), isFalse);
      expect(_enabled(tester, '退出登录'), isFalse);
      ctrl.publish(_snapshot());
      await tester.pumpAndSettle();
      await _tap(tester, '退出登录');
      await _tap(tester, '取消');
      await _tap(tester, '退出登录');
      ctrl.publish(_snapshot(host: 'other.example'));
      await tester.pumpAndSettle();
      await _tap(tester, '确认退出');
      expect(ctrl.calls, ['sync']);
      await _tap(tester, '退出登录');
      await _tap(tester, '确认退出');
      expect(ctrl.calls, ['sync', 'logout']);
      expect(find.text('点击登录账号'), findsOneWidget);
      expect(find.text('立即同步'), findsNothing);
      expect(find.text('退出登录'), findsNothing);
    },
    variant: _phones,
  );

  testWidgets(
    'Mine keeps history and registration, TOTP login closes the route',
    (tester) async {
      final ctrl = await _pump(tester, snapshot: _snapshot(username: ''));
      await _tap(tester, '我的');
      await _tap(tester, '连接记录');
      expect(ctrl.toast?.title, '连接记录暂时不可用');
      expect(ctrl.toast?.isError, isTrue);
      await _tap(tester, '点击登录账号');
      expect(find.text('登录账号'), findsOneWidget);
      await _tap(tester, '注册新账号');
      final fields = find.byType(EditableText);
      await tester.enterText(fields.at(1), ' alice ');
      await tester.enterText(fields.at(2), 'password');
      await tester.pumpAndSettle();
      expect(_enabled(tester, '注册'), isFalse);
      await tester.enterText(fields.first, ' invite ');
      await tester.pumpAndSettle();
      await _tap(tester, '注册');
      expect(ctrl.calls, ['register invite alice password']);
      ctrl.publish(_snapshot(username: ''));
      await tester.pumpAndSettle();
      await _tap(tester, '登录');
      expect(ctrl.calls.last, 'login alice password ');
      ctrl.publish(_snapshot(username: '', totp: true));
      await tester.pumpAndSettle();
      expect(_enabled(tester, '登录'), isFalse);
      await tester.enterText(fields.last, '654321');
      await tester.pumpAndSettle();
      await _tap(tester, '登录');
      expect(ctrl.calls.last, 'login alice password 654321');
      ctrl.publish(_snapshot());
      await tester.pumpAndSettle();
      expect(find.byType(AccountLoginDialog), findsNothing);
      expect(find.text('立即同步'), findsOneWidget);
      expect(find.text('alice'), findsOneWidget);
    },
    variant: _phones,
  );

  testWidgets('Unconfigured mobile login opens network settings', (
    tester,
  ) async {
    await _pump(
      tester,
      snapshot: _snapshot(username: '', host: ''),
    );
    await _tap(tester, '我的');
    await _tap(tester, '点击登录账号');
    expect(_enabled(tester, '登录'), isFalse);
    await _tap(tester, '前往配置服务器');
    expect(find.text('使用自建信令服务器'), findsOneWidget);
    expect(find.byType(AccountLoginDialog), findsNothing);
  }, variant: _phones);

  testWidgets(
    'Device details keep record deletion and account removal separate',
    (tester) async {
      final mac = defaultTargetPlatform == TargetPlatform.macOS;
      var accept = true;
      String? message;
      if (mac) {
        const channel = MethodChannel('cn.farlink.app/native');
        final messenger = tester.binding.defaultBinaryMessenger;
        messenger.setMockMethodCallHandler(channel, (call) async {
          if (call.method != 'showDeviceConfirmation') return null;
          message = call.arguments['message'] as String;
          return {'confirmed': accept};
        });
        addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
      }
      final ctrl = await _pump(tester);
      await _tap(tester, '全部设备');
      await _details(tester, local: true);
      expect(find.text('移出账号'), findsNothing);
      expect(find.text('删除设备'), findsNothing);
      await tester.binding.handlePopRoute();
      await tester.pumpAndSettle();

      await _details(tester);
      await _tap(tester, '删除设备');
      if (mac) {
        expect(message, contains('不会解除账号绑定'));
      } else {
        expect(find.textContaining('不会解除账号绑定'), findsOneWidget);
        await _tap(tester, '删除');
      }
      expect(ctrl.calls, ['delete peer']);
      accept = false;
      await _details(tester);
      await _tap(tester, '移出账号');
      if (mac) {
        expect(message, contains('alice'));
        expect(message, contains('ID peer'));
      } else {
        expect(find.textContaining('alice'), findsWidgets);
        expect(find.textContaining('ID peer'), findsOneWidget);
        await _tap(tester, '取消');
      }
      expect(ctrl.calls, ['delete peer']);
      accept = true;
      await _details(tester);
      await _tap(tester, '移出账号');
      if (!mac) await _tap(tester, '确认移出');
      expect(ctrl.calls, ['delete peer', 'revoke peer']);
    },
    variant: _all,
  );

  testWidgets('An old device confirmation cannot revoke a different binding', (
    tester,
  ) async {
    final ctrl = await _pump(tester);
    await _tap(tester, '全部设备');
    for (final next in [
      _snapshot(username: ''),
      _snapshot(username: 'bob'),
      _snapshot(host: 'other.example'),
      _snapshot(port: 9000),
      _snapshot(key: 'replacement'),
      _snapshot(member: false),
      _snapshot(busy: true),
      _snapshot(locked: true),
    ]) {
      ctrl.publish(_snapshot());
      await tester.pumpAndSettle();
      await _details(tester);
      await _tap(tester, '移出账号');
      ctrl.publish(next);
      await tester.pumpAndSettle();
      await _tap(tester, '确认移出');
      expect(ctrl.calls, isEmpty);
    }
    ctrl.publish(_snapshot());
    await tester.pumpAndSettle();
    await _details(tester);
    ctrl.publish(_snapshot(username: 'bob'));
    await tester.pumpAndSettle();
    await _tap(tester, '移出账号');
    expect(find.text('确认移出'), findsNothing);
    expect(ctrl.calls, isEmpty);

    for (final next in [_snapshot(member: false), _snapshot(username: '')]) {
      ctrl.publish(next);
      await tester.pumpAndSettle();
      await _details(tester);
      expect(find.text('移出账号'), findsNothing);
      expect(find.text('删除设备'), findsOneWidget);
      await tester.binding.handlePopRoute();
      await tester.pumpAndSettle();
    }
  }, variant: const TargetPlatformVariant({TargetPlatform.android}));
}

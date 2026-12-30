import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/remote_assist_page.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false) {
    publish(false, true);
  }

  final assistance = <bool>[];
  final sameAccount = <bool>[];
  final confirmIncoming = <bool>[];
  bool reflectSettings = true;
  final preferences = <Map<String, dynamic>>[];

  void publish(
    bool? allowAssistance,
    bool trustedOnly, {
    bool? sameAccount,
    bool? confirmIncomingConnections,
  }) {
    state = state.copyWith(
      settingsTab: 1,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: 'windows',
          microphonePlaybackAllowed: true,
          allowRemoteAssist: allowAssistance,
          allowSameAccountControl: sameAccount,
          sameAccountControlEffective: sameAccount == null ? null : false,
          confirmIncomingConnections: confirmIncomingConnections,
          trustedDevicesOnly: trustedOnly,
        ),
      ),
    );
  }

  @override
  int? sendRemoteAssistRequest(bool enabled) {
    assistance.add(enabled);
    if (reflectSettings) {
      publish(
        enabled,
        state.snapshot.local.trustedDevicesOnly,
        sameAccount: state.snapshot.local.allowSameAccountControl,
        confirmIncomingConnections:
            state.snapshot.local.confirmIncomingConnections,
      );
    }
    return 0;
  }

  @override
  int? sendSameAccountControlRequest(bool enabled) {
    sameAccount.add(enabled);
    if (reflectSettings) {
      publish(
        state.configuredRemoteAssist,
        state.snapshot.local.trustedDevicesOnly,
        sameAccount: enabled,
        confirmIncomingConnections:
            state.snapshot.local.confirmIncomingConnections,
      );
    }
    return 0;
  }

  @override
  int? sendConfirmIncomingConnectionsRequest(bool enabled) {
    confirmIncoming.add(enabled);
    if (reflectSettings) {
      publish(
        state.configuredRemoteAssist,
        state.snapshot.local.trustedDevicesOnly,
        sameAccount: state.snapshot.local.allowSameAccountControl,
        confirmIncomingConnections: enabled,
      );
    }
    return 0;
  }

  @override
  int? sendLocalPreference(Map<String, Object?> patch) {
    preferences.add(patch);
    return 0;
  }

  ToastMessage? get toast => state.latestToast;

  @override
  Future<bool> updateSettings(Map<String, dynamic> patch) async {
    preferences.add(patch);
    return true;
  }
}

Finder _switchInRow(String title) {
  return find.descendant(
    of: find.ancestor(of: find.text(title), matching: find.byType(Row)).first,
    matching: find.byType(ShadSwitch),
  );
}

Future<void> _mount(
  WidgetTester tester,
  _Controller controller,
  Widget page,
) async {
  tester.view.physicalSize = const Size(1280, 1020);
  tester.view.devicePixelRatio = 1;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: ShadApp(theme: buildFarlinkTheme(Brightness.light), home: page),
    ),
  );
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('host media follows the authorized session without extra switches', (tester) async {
    final ctrl = _Controller()..publish(true, true);
    await _mount(tester, ctrl, const SettingsPage(initialTab: 1));
    expect(find.text('允许发送真彩 4:4:4'), findsNothing);
    expect(find.text('允许接收控制端麦克风'), findsNothing);
    expect(find.text('允许播放控制端麦克风'), findsNothing);
    expect(ctrl.preferences, isEmpty);
  });

  testWidgets('Security keeps real switches and no verification selector', (
    tester,
  ) async {
    final controller = _Controller();
    await _mount(tester, controller, const SettingsPage(initialTab: 1));

    expect(find.text('远程协助验证'), findsOneWidget);
    final unsupported = find.text('当前版本暂不支持选择密码类型。');
    expect(unsupported, findsOneWidget);
    expect(find.text('连接前本机弹窗确认'), findsOneWidget);
    expect(find.text('验证码连接'), findsNothing);
    expect(find.text('仅使用临时验证码'), findsNothing);
    expect(find.text('固定密码与临时验证码'), findsNothing);

    final assist = _switchInRow('允许他人远程协助');
    final trust = _switchInRow('仅允许受信任设备连接');
    await tester.tap(find.text('受信任设备'));
    await tester.pumpAndSettle();
    expect(find.text('暂无受信任设备'), findsOneWidget);
    expect(find.text('仅允许受信任设备连接本机'), findsNothing);
    await tester.tap(find.text('完成'));
    await tester.pumpAndSettle();
    expect(controller.preferences, isEmpty);
    expect(tester.widget<ShadSwitch>(assist).value, isFalse);
    expect(tester.widget<ShadSwitch>(trust).value, isTrue);
    await tester.tap(assist);
    await tester.tap(trust);
    await tester.pumpAndSettle();
    expect(controller.assistance, [true]);
    expect(controller.preferences, [
      {'trusted_devices_only': false},
    ]);

    controller.publish(true, false);
    await tester.pumpAndSettle();
    expect(tester.widget<ShadSwitch>(assist).value, isTrue);
    expect(tester.widget<ShadSwitch>(trust).value, isFalse);
    expect(unsupported, findsOneWidget);
  });

  testWidgets('Security shows unsupported policies and verifies native writes', (
    tester,
  ) async {
    final controller = _Controller()..publish(null, true);
    await _mount(tester, controller, const SettingsPage(initialTab: 1));
    final assist = _switchInRow('允许他人远程协助');
    final account = _switchInRow('允许同账号控制本设备');
    final confirm = _switchInRow('连接前本机弹窗确认');
    expect(account, findsNothing);
    expect(assist, findsNothing);
    expect(confirm, findsNothing);
    expect(find.text('当前核心不支持同账号控制。'), findsOneWidget);
    expect(find.text('当前核心不支持连接前本机弹窗确认。'), findsOneWidget);

    controller.publish(false, true, sameAccount: false, confirmIncomingConnections: false);
    controller.reflectSettings = false;
    await tester.pumpAndSettle();
    await tester.tap(account);
    await tester.pumpAndSettle();
    expect(tester.widget<ShadSwitch>(account).value, isFalse);
    expect(controller.toast?.isError, isTrue);
    await tester.tap(assist);
    await tester.pumpAndSettle();
    expect(tester.widget<ShadSwitch>(assist).value, isFalse);
    expect(controller.toast?.isError, isTrue);
    await tester.tap(confirm);
    await tester.pumpAndSettle();
    expect(tester.widget<ShadSwitch>(confirm).value, isFalse);
    expect(controller.toast?.isError, isTrue);

    controller.reflectSettings = true;
    await tester.tap(account);
    await tester.pumpAndSettle();
    expect(tester.widget<ShadSwitch>(account).value, isTrue);
    expect(
      find.text('已开启，须允许远程协助且账号设备已验证后才会生效。'),
      findsOneWidget,
    );
    expect(controller.toast?.isError, isFalse);
    expect(controller.sameAccount, [true, true]);
    await tester.tap(confirm);
    await tester.pumpAndSettle();
    expect(tester.widget<ShadSwitch>(confirm).value, isTrue);
    expect(controller.confirmIncoming, [true, true]);
  });

  test('nonboolean native policy values do not advertise support', () {
    final local = LocalDeviceState.fromJson({
      'allow_remote_assist': 'true',
      'allow_same_account_control': 'true',
      'same_account_control_effective': 1,
      'confirm_incoming_connections': 'true',
      'incoming_confirmation_ui': 1,
    });
    expect(local.reportedRemoteAssist, isNull);
    expect(local.allowSameAccountControl, isNull);
    expect(local.sameAccountControlEffective, isNull);
    expect(local.confirmIncomingConnections, isNull);
    expect(local.incomingConfirmationUi, isNull);
  });

  testWidgets(
    'Remote Assist no longer promises a verification mode or rotation',
    (tester) async {
      final controller = _Controller();
      await _mount(
        tester,
        controller,
        RemoteAssistPage(
          onConnectPartner: (_) {},
          onOpenSecuritySettings: () {},
        ),
      );
      expect(find.text('访问密码'), findsOneWidget);
      expect(find.text('验证方式：'), findsNothing);
      expect(find.text('每次远控结束刷新'), findsNothing);
      expect(find.text('仅使用临时验证码'), findsNothing);
      expect(find.text('复制并分享'), findsOneWidget);
      expect(controller.assistance, isEmpty);
      expect(controller.preferences, isEmpty);
    },
  );
}

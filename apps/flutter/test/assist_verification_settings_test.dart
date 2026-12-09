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
  final preferences = <Map<String, dynamic>>[];

  void publish(bool allowAssistance, bool trustedOnly) {
    state = state.copyWith(
      settingsTab: 1,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: 'windows',
          allowRemoteAssist: allowAssistance,
          trustedDevicesOnly: trustedOnly,
        ),
      ),
    );
  }

  @override
  void setAllowRemoteAssist(bool enabled) => assistance.add(enabled);

  @override
  Future<bool> updateSettings(Map<String, dynamic> patch) async {
    preferences.add(patch);
    return true;
  }
}

Finder _switchInRow(String title) {
  final directSwitchRow = find.byWidgetPredicate(
    (widget) =>
        widget is Row && widget.children.any((child) => child is ShadSwitch),
  );
  return find.descendant(
    of: find.ancestor(of: find.text(title), matching: directSwitchRow),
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
  testWidgets('Security keeps real switches and no verification selector', (
    tester,
  ) async {
    final controller = _Controller();
    await _mount(tester, controller, const SettingsPage(initialTab: 1));

    expect(find.text('远程协助验证'), findsOneWidget);
    final unsupported = find.text('当前版本不支持选择密码类型或开启连接前弹窗确认。');
    expect(unsupported, findsOneWidget);
    expect(find.text('验证码连接'), findsNothing);
    expect(find.text('仅使用临时验证码'), findsNothing);
    expect(find.text('固定密码与临时验证码'), findsNothing);

    final assist = _switchInRow('允许他人远程协助');
    final trust = _switchInRow('仅允许受信任设备连接');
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
          onOpenLanConnect: () {},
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

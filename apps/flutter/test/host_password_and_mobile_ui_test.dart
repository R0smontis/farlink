import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/mobile_home_shell.dart';
import 'package:farlink_app/ui/split_home/remote_assist_page.dart';
import 'package:farlink_app/ui/split_home/split_home_shell.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _HostPasswordTestController extends FarlinkController {
  _HostPasswordTestController(
    FarlinkAppState initial, {
    super.mobilePlatformForTesting,
  }) : super(autoStartCore: false) {
    state = initial;
  }

  final commands = <Map<String, dynamic>>[];
  Map<String, dynamic> nextReply = const {'ok': true};

  @override
  Map<String, dynamic>? sendHostPasswordCommand(Map<String, dynamic> request) {
    commands.add(Map<String, dynamic>.from(request));
    return nextReply;
  }

  void publishSnapshot(CoreSnapshot snapshot) {
    state = state.copyWith(snapshot: snapshot);
  }
}

Widget _wrapWithTheme(
  FarlinkController controller,
  Widget child,
) {
  return ProviderScope(
    overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
    child: ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      builder: (_, inner) => FarlinkThemeScope(
        tokens: FarlinkTokens.light,
        accent: FarlinkAccent.signalOrange,
        child: DefaultTextStyle.merge(
          style: TextStyle(
            fontFamily: farlinkDefaultFontFamily(),
            fontFamilyFallback: farlinkFontFamilyFallback(),
          ),
          child: inner ?? const SizedBox.shrink(),
        ),
      ),
      home: child,
    ),
  );
}

void main() {
  test('access password validation and font fallback helpers', () {
    expect(isValidFarlinkAccessPassword('Abc123'), isTrue);
    expect(isValidFarlinkAccessPassword('a b c d'), isTrue);
    expect(isValidFarlinkAccessPassword('12345'), isFalse);
    expect(isValidFarlinkAccessPassword('      '), isFalse);
    expect(isValidFarlinkAccessPassword('abc@123'), isFalse);
    expect(isValidFarlinkAccessPassword('中文密码123'), isFalse);
    expect(isValidFarlinkAccessPassword('a' * 65), isFalse);
    expect(farlinkFontFamilyFallback(), isNotEmpty);
  });

  testWidgets(
    'RemoteAssistPage never shows fake dots for empty password and shows server shortcut',
    (tester) async {
      tester.view.physicalSize = const Size(920, 680);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      var openedNetworkSettings = 0;
      final ctrl = _HostPasswordTestController(
        const FarlinkAppState(
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(
              deviceId: '',
              password: '',
              signalConnected: false,
              lanAvailable: true,
              lanListening: true,
              lanAddress: '192.168.1.55',
              lanPort: 52888,
              lanPassword: 'LanPass99',
            ),
          ),
        ),
      );

      await tester.pumpWidget(
        _wrapWithTheme(
          ctrl,
          RemoteAssistPage(
            onConnectPartner: (_) {},
            onOpenSecuritySettings: () {},
            onOpenLanConnect: () {},
            onOpenNetworkSettings: () => openedNetworkSettings++,
          ),
        ),
      );
      await tester.pumpAndSettle();

      expect(find.text('••••••••'), findsNothing);
      expect(find.text('未连接信令'), findsOneWidget);
      expect(find.text('配置服务器'), findsOneWidget);
      expect(find.text('192.168.1.55:52888'), findsOneWidget);
      expect(find.text('LanPass99'), findsOneWidget);
      expect(find.bySemanticsLabel('复制设备 ID'), findsNothing);
      expect(find.bySemanticsLabel('复制局域网直连密码'), findsOneWidget);

      await tester.tap(find.text('配置服务器'));
      await tester.pumpAndSettle();
      expect(openedNetworkSettings, 1);

      expect(ctrl.refreshLanPassword(), isTrue);
      expect(ctrl.commands.last, {'op': 'refresh_lan_password'});
      expect(ctrl.setLanPassword('NewLan88'), isTrue);
      expect(ctrl.commands.last, {
        'op': 'set_lan_password',
        'password': 'NewLan88',
      });
    },
  );

  testWidgets(
    'RemoteAssistPage toggles, refreshes, and sets host signaling password',
    (tester) async {
      tester.view.physicalSize = const Size(920, 680);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _HostPasswordTestController(
        const FarlinkAppState(
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(
              deviceId: '231726757',
              password: 'HostPw42',
              signalConnected: true,
              lanAvailable: true,
              lanListening: true,
              lanAddress: '192.168.1.55',
              lanPort: 52888,
              lanPassword: 'LanPw42',
            ),
          ),
        ),
      );

      await tester.pumpWidget(
        _wrapWithTheme(
          ctrl,
          RemoteAssistPage(
            onConnectPartner: (_) {},
            onOpenSecuritySettings: () {},
            onOpenLanConnect: () {},
          ),
        ),
      );
      await tester.pumpAndSettle();

      expect(find.bySemanticsLabel('复制设备 ID'), findsOneWidget);
      expect(find.text('HostPw42'), findsOneWidget);
      await tester.tap(find.bySemanticsLabel('隐藏密码'));
      await tester.pumpAndSettle();
      expect(find.text('HostPw42'), findsNothing);
      expect(find.text('••••••••'), findsOneWidget);
      expect(find.text('LanPw42'), findsOneWidget);

      await tester.tap(find.bySemanticsLabel('显示密码'));
      await tester.pumpAndSettle();
      expect(find.text('HostPw42'), findsOneWidget);

      await tester.tap(find.bySemanticsLabel('刷新局域网直连密码'));
      await tester.pumpAndSettle();
      expect(ctrl.commands.last, {'op': 'refresh_lan_password'});

      await tester.tap(find.bySemanticsLabel('随机刷新访问密码'));
      await tester.pumpAndSettle();
      expect(ctrl.commands.last, {'op': 'refresh_host_password'});

      expect(ctrl.setHostPassword('Custom99'), isTrue);
      expect(ctrl.commands.last, {
        'op': 'set_host_password',
        'password': 'Custom99',
      });
    },
  );

  testWidgets(
    'SplitHomeShell renders the revised 3-tab MobileHomeShell on narrow viewports',
    (tester) async {
      tester.view.physicalSize = const Size(390, 844);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _HostPasswordTestController(
        const FarlinkAppState(
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(
              deviceId: '231726757',
              platform: 'android',
              signalConnected: true,
            ),
            devices: [
              DeviceEntry(
                id: '518229001',
                displayName: 'Studio Desktop',
                online: true,
                presenceKnown: true,
                platform: 'windows',
              ),
            ],
          ),
        ),
        mobilePlatformForTesting: 'android',
      );

      await tester.pumpWidget(_wrapWithTheme(ctrl, const SplitHomeShell()));
      await tester.pumpAndSettle();

      expect(find.byType(MobileHomeShell), findsOneWidget);
      expect(find.text('我的设备'), findsOneWidget);
      expect(find.text('远程协助'), findsOneWidget);
      expect(find.text('我的'), findsOneWidget);
      expect(find.text('Studio Desktop'), findsOneWidget);

      await tester.tap(find.text('远程协助'));
      await tester.pumpAndSettle();
      expect(find.text('远控伙伴设备'), findsOneWidget);
      expect(find.text('开始远控'), findsOneWidget);

      await tester.tap(find.text('我的'));
      await tester.pumpAndSettle();
      expect(find.text('信令服务器设置'), findsOneWidget);
      expect(find.text('关于 Farlink'), findsOneWidget);
    },
  );
}

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

class _Controller extends FarlinkController {
  _Controller(String platform, {required bool signedIn})
    : super(autoStartCore: false, persistLocalUiPrefs: false) {
    state = FarlinkAppState(
      section: HomeSection.allDevices,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: platform,
          hostName: 'Local phone',
          deviceId: '555333111',
          lanAddress: '192.0.2.10',
        ),
        devices: const [
          DeviceEntry(id: 'pc', displayName: 'PC', platform: 'windows'),
          DeviceEntry(id: 'ios', displayName: 'iPhone', platform: 'ios'),
          DeviceEntry(
            id: 'lan-1',
            displayName: 'LAN phone',
            platform: 'android',
            lan: true,
            lanAddress: '192.0.2.8',
            lanPort: 53000,
            lanDeviceId: 'lan-peer',
            hasSavedPassword: true,
          ),
        ],
        account: AccountState(
          signedIn: signedIn,
          devices: const [
            AccountDeviceEntry(
              deviceId: '123456789',
              name: 'Account phone',
              platform: 'android',
              publicKey: '',
              online: true,
              lastSeen: 1,
            ),
          ],
        ),
      ),
    );
  }

  final ids = <(String, String, bool, bool)>[];
  final lan = <(String, int, String, String, bool, bool)>[];

  void reject(String target, {required bool direct}) {
    state = state.copyWith(
      pendingError: ConnectErrorReport.forFailure(
        targetId: target,
        credentialRejected: true,
        signalConnected: true,
        isLan: direct,
      ),
    );
  }

  @override
  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    ids.add((remoteId, password, rememberPassword, viewOnly));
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
    lan.add((address, port, savedDeviceId, password, rememberPassword, viewOnly));
  }
}

Future<void> _tap(WidgetTester tester, String text) async {
  final target = find.text(text).last;
  await tester.ensureVisible(target);
  await tester.tap(target);
  await tester.pumpAndSettle();
}

Future<_Controller> _open(WidgetTester tester, {bool signedIn = false}) async {
  final ctrl = _Controller(
    defaultTargetPlatform.name.toLowerCase(),
    signedIn: signedIn,
  );
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = ctrl.state.mobileViewer
      ? const Size(390, 844)
      : const Size(1100, 800);
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: const FarlinkApp(),
    ),
  );
  await tester.pumpAndSettle();
  if (ctrl.state.mobileViewer) await _tap(tester, '全部设备');
  expect(find.byType(AllDevicesPage), findsOneWidget);
  expect(ctrl.ids, isEmpty);
  expect(ctrl.lan, isEmpty);
  return ctrl;
}

void main() {
  const viewers = TargetPlatformVariant({
    TargetPlatform.macOS,
    TargetPlatform.windows,
    TargetPlatform.android,
    TargetPlatform.iOS,
  });

  testWidgets(
    'Account Android opens a conditional watch request only after submission',
    (tester) async {
      final ctrl = await _open(tester, signedIn: true);
      expect(find.text('LAN phone'), findsNothing);
      await _tap(tester, 'Account phone');
      expect(find.textContaining('旧版可能不支持'), findsOneWidget);
      expect(find.text('输入访问密码'), findsOneWidget);
      expect(find.text('文件传输'), findsNothing);
      expect(find.text('关机'), findsNothing);
      final submit = ctrl.state.mobileViewer ? '立即连接' : '以观看模式连接';
      await _tap(tester, submit);
      expect(ctrl.ids, isEmpty);
      await _tap(tester, '取消');
      expect(ctrl.ids, isEmpty);
      await _tap(tester, 'Account phone');
      await tester.enterText(find.byType(EditableText).last, 'id-password');
      await tester.pumpAndSettle();
      await _tap(tester, submit);
      expect(ctrl.ids, [('123456789', 'id-password', false, true)]);
      expect(ctrl.lan, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
    variant: viewers,
  );

  testWidgets(
    'Android LAN prompts for this session and allows requesting gestures',
    (tester) async {
      final ctrl = await _open(tester);
      await _tap(tester, 'LAN phone');
      expect(find.text('输入局域网直连密码'), findsOneWidget);
      expect(ctrl.lan, isEmpty);
      await tester.enterText(find.byType(EditableText).last, 'lan-password');
      final mobile = ctrl.state.mobileViewer;
      await _tap(tester, mobile ? '仅观看模式（不发送控制输入）' : '仅观看模式');
      await _tap(tester, mobile ? '立即连接' : '连接');
      expect(ctrl.lan, [
        ('192.0.2.8', 53000, 'lan-peer', 'lan-password', false, false),
      ]);
      expect(ctrl.ids, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
    variant: viewers,
  );

  testWidgets(
    'Retrying a known Android ID or endpoint still asks for its password',
    (tester) async {
      final ctrl = await _open(tester);
      ctrl.reject('123456789', direct: false);
      await tester.pumpAndSettle();
      await _tap(tester, '重试连接');
      expect(find.text('以观看模式连接'), findsOneWidget);
      await _tap(tester, '取消');
      ctrl.reject('192.0.2.8:53000', direct: true);
      await tester.pumpAndSettle();
      await _tap(tester, '重新输入密码');
      expect(find.text('输入局域网直连密码'), findsOneWidget);
      expect(find.text('以观看模式连接'), findsOneWidget);
      expect(ctrl.ids, isEmpty);
      expect(ctrl.lan, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
    variant: TargetPlatformVariant.only(TargetPlatform.linux),
  );

  testWidgets(
    'Android local row and iOS only open details',
    (tester) async {
      final ctrl = await _open(tester);
      for (final name in ['Local phone', 'iPhone']) {
        await _tap(tester, name);
        expect(find.text('设备系统'), findsOneWidget);
        expect(find.text('立即连接'), findsNothing);
        await tester.binding.handlePopRoute();
        await tester.pumpAndSettle();
      }
      await tester.binding.handlePopRoute();
      await tester.pumpAndSettle();
      await _tap(tester, '远程协助');
      for (final target in ['555 333 111', '192.0.2.10', '[::1]:53000']) {
        await tester.enterText(find.byType(EditableText), target);
        await tester.pumpAndSettle();
        await _tap(tester, '开始远控');
        expect(find.text('立即连接'), findsNothing);
        expect(ctrl.state.latestToast?.title, '不能连接本机');
      }
      expect(ctrl.ids, isEmpty);
      expect(ctrl.lan, isEmpty);
      await tester.pumpWidget(const SizedBox());
    },
    variant: TargetPlatformVariant.only(TargetPlatform.android),
  );
}

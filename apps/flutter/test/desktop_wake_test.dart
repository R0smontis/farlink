import 'package:farlink_app/core/desktop_wake.dart';
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/device_home_page.dart';
import 'package:farlink_app/ui/split_home/device_tools.dart';
import 'package:farlink_app/ui/widgets/home_dialog.dart';
import 'package:flutter/gestures.dart' show kSecondaryButton;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show ShadApp;

const _mac = TargetPlatformVariant({TargetPlatform.macOS});
const _pc = DeviceEntry(
  id: 'desktop',
  displayName: 'PC',
  presenceKnown: true,
  platform: 'windows',
  wakeMac: '02:00:00:00:00:01',
);

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false, persistLocalUiPrefs: false) {
    state = const FarlinkAppState(
      selectedDeviceId: 'desktop',
      snapshot: CoreSnapshot(devices: [_pc]),
      quickLaunchByDevice: {
        'desktop': [
          QuickLaunchItem(id: 'test', title: 'Example', command: 'test'),
        ],
      },
    );
  }

  final sent = <String>[];
  @override
  void wakeDevice(String wakeMac, {String deviceId = ''}) {
    if (desktopWake.start(deviceId)) sent.add(deviceId);
  }
}

void main() {
  test(
    'wake errors explain authorization separately from network delivery',
    () {
      expect(wakeFailureHint('router_offline'), contains('当前账号'));
      expect(wakeFailureHint('wake_timeout'), contains('回执'));
      expect(wakeFailureHint('wake_mac_unknown'), contains('MAC'));
      expect(wakeFailureHint('network_error'), isNull);
    },
  );

  testWidgets('wake countdown is per device and survives until real presence', (
    tester,
  ) async {
    final wake = DesktopWakeRequests();
    addTearDown(wake.dispose);
    expect(wake.start('a'), isTrue);
    wake.sent('a', routed: true);
    await tester.pump(const Duration(seconds: 5));
    expect(wake.start('a'), isFalse);
    expect(wake['a']?.seconds, 35);
    expect(wake['a']?.delivery, WakeDelivery.router);
    expect(wake.start('b'), isTrue);
    const before = CoreSnapshot();
    wake.reconcile(
      before,
      const CoreSnapshot(
        devices: [
          DeviceEntry(id: 'a', displayName: 'same name', online: true),
          DeviceEntry(id: 'b', displayName: 'same name', presenceKnown: true),
        ],
      ),
    );
    expect(wake['a'], isNull);
    expect(wake['b']?.seconds, 40);
    expect(wake['b']?.delivery, WakeDelivery.pending);
    wake.fail('b');
    expect(wake['b']?.sendFailed, isTrue);
    expect(wake['b']?.seconds, 0);
    expect(wake.start('b'), isTrue);
    wake.reconcile(
      before,
      const CoreSnapshot(
        account: AccountState(username: 'other', signedIn: true),
      ),
    );
    expect(wake['b'], isNull);
  });

  testWidgets('Mac wake button, toolbar, timeout, troubleshooting and retry', (
    tester,
  ) async {
    final controller = _Controller();
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(920, 780);
    addTearDown(tester.view.reset);
    void unexpected() => fail('An offline tool launched');
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: DeviceHomePage(
            device: _pc,
            onEnterDesktop: unexpected,
            onAddQuickLaunch: unexpected,
            onWatchMode: unexpected,
            onFileTransfer: unexpected,
            onPortForward: unexpected,
            onOpenMoreTools: unexpected,
            onShutdown: unexpected,
            onReboot: unexpected,
            onLaunchQuickItem: (_) => unexpected(),
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    final power = find.byKey(const ValueKey('device-wake-button'));
    final center = tester.getCenter(power);
    for (final label in ['关机', '远程开机', '重启', '文件传输']) {
      expect(find.text(label), findsOneWidget);
    }
    final labels = tester
        .widgetList<Text>(find.byType(Text))
        .map((w) => w.data);
    expect(labels.where(DeviceTool.values.map((t) => t.label).contains), [
      '关机',
      '远程开机',
      '重启',
      '文件传输',
    ]);
    await tester.tapAt(center + const Offset(135, 0));
    await tester.tap(power, buttons: kSecondaryButton);
    await tester.tap(find.text('关机'));
    await tester.tap(find.text('Example'), warnIfMissed: false);
    expect(controller.sent, isEmpty);
    await tester.tap(power);
    await tester.pump();
    expect(find.text('00:40'), findsOneWidget);
    expect(find.text('正在开机'), findsOneWidget);
    final ring = find.descendant(
      of: find.byType(DeviceHomePage),
      matching: find.byType(RotationTransition),
    );
    final before = tester.widget<RotationTransition>(ring).turns.value;
    await tester.pump(const Duration(milliseconds: 240));
    expect(tester.widget<RotationTransition>(ring).turns.value, isNot(before));
    await tester.tap(find.text('远程开机'));
    await tester.pump(const Duration(seconds: 3));
    expect(find.text('00:37'), findsOneWidget);
    expect(controller.sent, ['desktop']);
    expect(tester.getCenter(power), center);
    await tester.pump(const Duration(seconds: 37));
    await tester.pumpAndSettle();
    expect(find.text('正在开机'), findsNothing);
    expect(find.text('无法开机，请排查以下原因'), findsOneWidget);
    expect(tester.getCenter(power).dy, greaterThan(center.dy));
    await tester.tap(find.text('查看教程'));
    await tester.pumpAndSettle();
    expect(find.text('远程开机排查'), findsOneWidget);
    await tester.tap(find.text('完成'));
    await tester.pumpAndSettle();
    await tester.tap(find.bySemanticsLabel('关闭开机提示'));
    await tester.pumpAndSettle();
    expect(tester.getCenter(power), center);
    await tester.tap(find.text('远程开机'));
    await tester.pump();
    expect(controller.sent, ['desktop', 'desktop']);
    controller.desktopWake.sent('desktop', routed: false);
    await tester.pump();
    expect(find.text('已在本地广播'), findsOneWidget);
    await tester.pump(const Duration(seconds: 40));
    await tester.pumpAndSettle();
    expect(find.textContaining('本地广播只能到达当前局域网'), findsOneWidget);
    controller.desktopWake.sent('desktop', routed: true);
    await tester.pump();
    expect(find.textContaining('本地广播只能到达当前局域网'), findsOneWidget);
    await tester.tap(find.text('远程开机'));
    controller.desktopWake.sent('desktop', routed: true);
    await tester.pump();
    expect(find.text('路由端已发送'), findsOneWidget);
    await tester.pump(const Duration(seconds: 40));
    await tester.pumpAndSettle();
    expect(find.text('路由端已发送唤醒包，设备仍未上线'), findsOneWidget);
    await tester.tap(find.text('远程开机'));
    controller.desktopWake.fail('desktop');
    await tester.pumpAndSettle();
    expect(find.textContaining('开机指令发送失败'), findsOneWidget);
    expect(find.text('正在开机'), findsNothing);
    await tester.pumpWidget(const SizedBox.shrink());
  }, variant: _mac);

  testWidgets('home sheet descends and fades, then rises on dismissal', (
    tester,
  ) async {
    await tester.pumpWidget(
      ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: Builder(
          builder: (context) => GestureDetector(
            onTap: () => showHomeDialog<void>(
              context: context,
              builder: (context) => Center(
                child: GestureDetector(
                  onTap: () => Navigator.of(context).pop(),
                  child: const Text('sheet'),
                ),
              ),
            ),
            child: const Text('open'),
          ),
        ),
      ),
    );
    await tester.tap(find.text('open'));
    await tester.pump();
    final sheet = find.text('sheet');
    final start = tester.getCenter(sheet).dy;
    final opacity = find
        .ancestor(of: sheet, matching: find.byType(FadeTransition))
        .first;
    await tester.pump(const Duration(milliseconds: 115));
    final middle = tester.getCenter(sheet).dy;
    expect(
      tester.widget<FadeTransition>(opacity).opacity.value,
      closeTo(.5, .01),
    );
    await tester.pump(const Duration(milliseconds: 115));
    final stop = tester.getCenter(sheet).dy;
    expect(start, lessThan(middle));
    expect(stop - start, inInclusiveRange(10, 20));
    expect(middle, closeTo((start + stop) / 2, .1));
    await tester.tap(sheet);
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 95));
    expect(tester.getCenter(sheet).dy, closeTo(middle, .1));
    await tester.pumpAndSettle();
    expect(sheet, findsNothing);
  }, variant: _mac);
}

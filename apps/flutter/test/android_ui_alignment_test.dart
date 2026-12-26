import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/split_home/mobile_home_shell.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _pc = DeviceEntry(
  id: 'pc',
  displayName: 'Windows PC',
  platform: 'windows',
  online: true,
  presenceKnown: true,
);
const _mac = DeviceEntry(
  id: 'mac',
  displayName: 'MacBook',
  platform: 'macos',
  online: false,
  presenceKnown: true,
);
const _local = LocalDeviceState(
  platform: 'android',
  deviceId: '100000000',
  hostName: '小米手机',
);
const _peer = RemoteSessionState(
  remoteId: 'pc',
  displayName: 'Windows PC',
  platform: 'windows',
  status: 'connected',
  width: 1920,
  height: 1080,
  maxFps: 144,
  maxCustomBitrateMbps: 500,
  supportsHighFps: true,
);

class _AndroidController extends FarlinkController {
  _AndroidController({bool session = false, bool watchOnly = false})
    : super(autoStartCore: false) {
    state = FarlinkAppState(
      snapshot: const CoreSnapshot(
        coreLoaded: true,
        local: _local,
        devices: [_pc, _mac],
      ),
      activeSessionId: session ? 'pc' : null,
      activeTextureId: session ? 19 : null,
      sessionOverrides: session
          ? {'pc': _peer.copyWith(watchOnly: watchOnly)}
          : const {},
    );
  }
  final connected = <String>[];
  final sentKeys = <int>[];
  final caps = <int>[];
  @override
  void setSessionQuality({
    int? qualityPreset,
    int? targetFps,
    int? bitrateCapBps,
    bool? customBitrate,
  }) {
    if (customBitrate == true && bitrateCapBps != null) caps.add(bitrateCapBps);
  }

  void removePc() {
    state = state.copyWith(
      snapshot: const CoreSnapshot(
        coreLoaded: true,
        local: _local,
        devices: [_mac],
      ),
    );
  }

  @override
  void sendKey({required int keyCode, required bool isDown}) {
    sentKeys.add(keyCode);
  }
}

void _handset(
  WidgetTester tester, {
  bool landscape = false,
  bool narrow = false,
}) {
  tester.view.devicePixelRatio = 3.75;
  tester.view.physicalSize = landscape
      ? const Size(3200, 1440)
      : Size(narrow ? 1200 : 1440, 3200);
  final safe = landscape
      ? const FakeViewPadding(left: 169, bottom: 75)
      : const FakeViewPadding(top: 169, bottom: 75);
  tester.view.padding = safe;
  tester.view.viewPadding = safe;
  addTearDown(tester.view.reset);
}

Widget _wrap(_AndroidController ctrl, {bool session = false}) {
  return ProviderScope(
    overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
    child: ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      home: session
          ? const ControlDeviceView()
          : MobileHomeShell(
              onConnectDevice: (device, {bool viewOnly = false}) async =>
                  ctrl.connected.add(device.id),
              onConnectPartner: ctrl.connected.add,
              onOpenLanConnect: () {},
              onOpenAccount: () {},
              onFileTransfer: (_) {},
              onPortForward: (_) {},
              onOpenMoreTools: (_) {},
              onAddQuickLaunch: (_) {},
              onShowDeviceInfo: (_, _) {},
              onRenameDevice: (_) {},
              onDeleteDevice: (_) {},
              onAddFavorite: () {},
              onOpenAbout: () {},
            ),
    ),
  );
}

Future<void> _tap(WidgetTester tester, String label) async {
  await tester.tap(find.text(label).last);
  await tester.pumpAndSettle();
}

Future<void> _back(WidgetTester tester) async {
  await tester.binding.handlePopRoute();
  await tester.pumpAndSettle();
}

void main() {
  testWidgets(
    '15S Pro insets, groups, preview and vanished peer cannot target another device',
    (tester) async {
      _handset(tester);
      final ctrl = _AndroidController();
      await tester.pumpWidget(_wrap(ctrl));
      await tester.pumpAndSettle();
      expect(
        tester.getTopLeft(find.text('可控设备')).dy,
        greaterThanOrEqualTo(169 / 3.75),
      );
      expect(
        tester.getBottomLeft(find.text('我的设备')).dy,
        lessThanOrEqualTo((3200 - 75) / 3.75),
      );
      await _tap(tester, '离线设备 1');
      expect(find.text('MacBook'), findsNothing);
      await _tap(tester, '离线设备 1');
      await tester.tap(find.byKey(const ValueKey('mobile-preview-connect-pc')));
      await tester.pumpAndSettle();
      expect(ctrl.connected, ['pc']);
      await _tap(tester, 'Windows PC');
      expect(find.text('我的设备'), findsNothing);
      await tester.tap(find.bySemanticsLabel('设备菜单'));
      await tester.pumpAndSettle();
      expect(find.text('设备详情'), findsOneWidget);
      await _back(tester);
      expect(find.text('进入桌面'), findsOneWidget);
      ctrl.removePc();
      await tester.pumpAndSettle();
      expect(find.text('设备已不在列表中'), findsOneWidget);
      expect(find.text('进入桌面'), findsNothing);
      expect(ctrl.connected, ['pc']);
    },
  );

  testWidgets('compact Android tools reorder, device groups and assist form', (
    tester,
  ) async {
    _handset(tester, narrow: true);
    final ctrl = _AndroidController();
    await tester.pumpWidget(_wrap(ctrl));
    await tester.pumpAndSettle();
    await _tap(tester, '全部设备');
    expect(find.text('手机/平板 1'), findsOneWidget);
    expect(find.text('小米手机'), findsOneWidget);
    expect(find.text('电脑 2'), findsOneWidget);
    await _tap(tester, 'Windows PC');
    await _tap(tester, '更多');
    await _tap(tester, '调整顺序');
    await tester.tap(find.bySemanticsLabel('下移').first);
    await tester.pump();
    await _tap(tester, '完成');
    await _back(tester);
    expect(ctrl.androidShortcuts.take(3), ['wake', 'shutdown', 'reboot']);
    expect(
      tester.getCenter(find.text('远程开机')).dx,
      lessThan(tester.getCenter(find.text('关机')).dx),
    );
    await _back(tester);
    await _back(tester);
    await _tap(tester, '远程协助');
    await _tap(tester, '开始远控');
    expect(ctrl.connected, isEmpty);
    await tester.enterText(find.byType(EditableText), '123 456 789');
    await tester.pump();
    await _tap(tester, '开始远控');
    expect(ctrl.connected, ['123456789']);
    await _tap(tester, '最近连接');
    await _back(tester);
    expect(find.text('远控伙伴设备'), findsOneWidget);
    expect(tester.takeException(), isNull);
  });

  testWidgets(
    'Android rail auto hides, subpage Back and keyboard respect landscape cutout',
    (tester) async {
      _handset(tester, landscape: true);
      final ctrl = _AndroidController(session: true);
      final requests = <MethodCall>[];
      tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        SystemChannels.platform,
        (call) async {
          requests.add(call);
          return null;
        },
      );
      addTearDown(
        () => tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
          SystemChannels.platform,
          null,
        ),
      );
      await tester.pumpWidget(_wrap(ctrl, session: true));
      await tester.pump(const Duration(seconds: 4));
      final handle = find.byKey(const ValueKey('android-control-handle'));
      expect(tester.getBottomRight(handle).dx, lessThanOrEqualTo(3200 / 3.75));
      await tester.tap(handle);
      await tester.pumpAndSettle();
      expect(tester.getTopLeft(find.text('退出远控')).dx, greaterThan(169 / 3.75));
      await _tap(tester, '旋转屏幕');
      expect(
        requests
            .where(
              (call) => call.method == 'SystemChrome.setPreferredOrientations',
            )
            .last
            .arguments,
        ['DeviceOrientation.portraitUp'],
      );
      await _tap(tester, '显示与画质');
      expect(find.text('超清'), findsOneWidget);
      expect(
        tester.getCenter(find.text('144')).dy,
        tester.getCenter(find.text('30')).dy,
      );
      await _tap(tester, '自定义码率');
      await tester.tap(find.bySemanticsLabel('提高 1 Mbps'));
      await tester.pump();
      expect(find.text('51 Mbps'), findsOneWidget);
      expect(ctrl.caps, isEmpty);
      await _tap(tester, '应用');
      expect(ctrl.caps, [51000000]);
      await _back(tester);
      expect(find.text('退出远控'), findsOneWidget);
      await _tap(tester, '键盘');
      expect(find.text('退出远控'), findsNothing);
      expect(find.text('输入法'), findsOneWidget);
      await _tap(tester, '快捷键');
      expect(find.text('电脑键盘'), findsOneWidget);
      await _back(tester);
      expect(find.text('断开远程连接？'), findsNothing);
      expect(find.text('快捷键'), findsNothing);
      expect(ctrl.sentKeys, isEmpty);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets('view-only Android rail does not dispatch remote key chords', (
    tester,
  ) async {
    _handset(tester, landscape: true);
    final ctrl = _AndroidController(session: true, watchOnly: true);
    await tester.pumpWidget(_wrap(ctrl, session: true));
    for (final name in ['键盘', '显示桌面', '展开所有窗口']) {
      await _tap(tester, name);
    }
    expect(ctrl.sentKeys, isEmpty);
    expect(find.text('快捷键'), findsNothing);
    await tester.pumpWidget(const SizedBox.shrink());
  });
}

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/mobile_account_client.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:farlink_app/ui/widgets/farlink_toast.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _PeerController extends FarlinkController {
  _PeerController() : super(autoStartCore: false) {
    showAccount(true);
  }

  int requests = 0;

  void showAccount(bool signedIn) {
    state = FarlinkAppState(
      settingsTab: 1,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'ios'),
        account: AccountState(signedIn: signedIn, username: signedIn ? 'user' : ''),
      ),
    );
  }

  @override
  Future<List<TrustedDeviceEntry>> loadMobileTrustedDevices() async {
    if (++requests == 1) throw StateError('offline');
    return const [
      TrustedDeviceEntry(
        deviceId: 'device-1',
        publicKey: 'peer',
        fingerprint: '11:22:33',
        name: 'MacBook Pro',
        source: 'account',
      ),
    ];
  }
}

void main() {
  test('default accent color is Glacier Blue and toast theme is top-center', () {
    expect(const FarlinkAppState().accentColor, FarlinkAccent.glacierBlue);
    final theme = buildFarlinkTheme(Brightness.light);
    expect(theme.colorScheme.primary, const Color(0xFF2563EB));
    expect(theme.primaryToastTheme.alignment, Alignment.topCenter);
    expect(theme.destructiveToastTheme.alignment, Alignment.topCenter);
  });

  test('buttons share a tighter radius and popovers respond without scaling', () {
    final theme = buildFarlinkTheme(Brightness.light);
    expect(farlinkCompactButtonRadius, BorderRadius.circular(2));
    expect(theme.radius, BorderRadius.circular(4));
    expect(theme.primaryToastTheme.radius, BorderRadius.circular(6));
    expect(theme.primaryDialogTheme.radius, BorderRadius.circular(8));
    expect(theme.popoverTheme.reverseDuration, const Duration(milliseconds: 25));
    expect(theme.popoverTheme.effects, hasLength(1));
    expect(theme.popoverTheme.effects!.single, isA<FadeEffect>());
    expect(theme.popoverTheme.effects!.single.duration, const Duration(milliseconds: 40));
    for (final button in [
      theme.primaryButtonTheme, theme.secondaryButtonTheme, theme.outlineButtonTheme,
      theme.destructiveButtonTheme, theme.ghostButtonTheme,
    ]) {
      expect(button.decoration!.border!.radius, BorderRadius.circular(4));
      expect(button.pressedBackgroundColor, isNotNull);
    }
  });

  testWidgets('session notices replace quickly, animate and let clicks through', (tester) async {
    final ctrl = FarlinkController(autoStartCore: false);
    var taps = 0;
    await tester.pumpWidget(ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: FarlinkToastLayer(
          sessionWindow: true,
          child: GestureDetector(key: const ValueKey('surface'),
              behavior: HitTestBehavior.opaque, onTap: () => taps++),
        ),
      ),
    ));
    final card = find.byKey(const ValueKey('farlink-toast'));
    final layer = tester.element(find.byKey(const ValueKey('surface')));
    ctrl.emitToast('已切换至观看模式', symbol: ToastSymbol.watch);
    await tester.pump();
    final start = tester.getTopLeft(card).dy;
    await tester.pump(const Duration(milliseconds: 200));
    expect(tester.getTopLeft(card).dy, greaterThan(start));
    expect(find.byIcon(LucideIcons.eye), findsOneWidget);
    await tester.tapAt(tester.getCenter(card));
    expect(taps, 1);
    await tester.pump(const Duration(milliseconds: 1800));
    ctrl.emitToast('已返回操作模式', symbol: ToastSymbol.control);
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.text('已切换至观看模式'), findsNothing);
    expect(find.text('已返回操作模式'), findsOneWidget);
    expect(card, findsOneWidget);
    await tester.pump(const Duration(seconds: 2));
    await tester.pump(const Duration(milliseconds: 150));
    expect(card, findsNothing);
    FarlinkToastLayer.pointerLock(layer, true);
    await tester.pumpAndSettle();
    expect(find.text('游戏鼠标已吸附'), findsOneWidget);
    ctrl.emitToast('连接失败', isError: true, detail: '远端设备已离线');
    await tester.pumpAndSettle();
    FarlinkToastLayer.pointerLock(layer, false);
    await tester.pumpAndSettle();
    expect(find.byIcon(LucideIcons.circleAlert), findsOneWidget);
    expect(find.text('远端设备已离线'), findsOneWidget);
    await tester.tap(find.text('连接失败'));
    await tester.pumpAndSettle();
    expect(card, findsNothing);
  });

  testWidgets('mobile notices follow safe insets, wrap and honor reduced motion', (tester) async {
    final ctrl = FarlinkController(autoStartCore: false);
    ctrl.state = const FarlinkAppState(snapshot: CoreSnapshot(
      local: LocalDeviceState(platform: 'android'),
    ));
    tester.view.physicalSize = const Size(320, 540);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.dark),
        home: const MediaQuery(
          data: MediaQueryData(
            size: Size(320, 540), disableAnimations: true,
            viewPadding: EdgeInsets.only(top: 52),
            textScaler: TextScaler.linear(1.5),
          ),
          child: FarlinkToastLayer(child: SizedBox.expand()),
        ),
      ),
    ));
    ctrl.emitToast('无法切换观看模式', detail: '连接已中断，请重新连接远端设备后再试。', isError: true);
    await tester.pump();
    await tester.pump();
    final card = find.byKey(const ValueKey('farlink-toast'));
    expect(tester.getTopLeft(card).dy, greaterThanOrEqualTo(52));
    expect(tester.getSize(card).width, lessThanOrEqualTo(292));
    await tester.pump(const Duration(seconds: 3));
    expect(card, findsOneWidget);
    await tester.tap(find.text('无法切换观看模式'));
    await tester.pump();
    await tester.pump();
    expect(card, findsNothing);
    expect(tester.takeException(), isNull);
  });

  test('unifiedDevices collapses duplicate cloud and LAN records for the same host into one entry', () {
    const snapshot = CoreSnapshot(
      coreLoaded: true,
      local: LocalDeviceState(deviceId: '394300542', platform: 'macos'),
      devices: [
        DeviceEntry(
          id: '587438370',
          displayName: 'DESKTOP-RC43HCL',
          hostName: 'DESKTOP-RC43HCL',
          platform: 'windows',
          online: true,
          presenceKnown: true,
        ),
        DeviceEntry(
          id: 'lan-630080c2',
          displayName: 'DESKTOP-RC43HCL',
          hostName: 'DESKTOP-RC43HCL',
          lan: true,
          lanAddress: '192.168.1.64',
          lanPort: 52888,
          lanDeviceId: '025a51ba',
          platform: 'windows',
          wakeMac: 'A0:AD:9F:17:64:85',
          hasSavedPassword: true,
        ),
        DeviceEntry(
          id: 'lan-8ff51bae',
          displayName: 'DESKTOP-RC43HCL',
          hostName: 'DESKTOP-RC43HCL',
          lan: true,
          lanAddress: '192.168.1.64',
          lanPort: 52888,
          lanDeviceId: '544db56d',
          platform: 'windows',
          wakeMac: 'A0:AD:9F:17:64:85',
          thumbnailPath: '/tmp/thumb.png',
        ),
      ],
      account: AccountState(
        signedIn: true,
        devices: [
          AccountDeviceEntry(
            deviceId: '587438370',
            name: 'DESKTOP-RC43HCL',
            platform: 'windows',
            publicKey: 'pk-win',
            online: true,
            presenceKnown: true,
            lastSeen: 1797086431,
          ),
        ],
      ),
    );

    final unified = snapshot.unifiedDevices;
    expect(unified.length, 1);
    final win = unified.single;
    expect(win.id, '587438370');
    expect(win.fromAccount, isTrue);
    expect(win.lanAddress, '192.168.1.64');
    expect(win.lanPort, 52888);
    expect(win.wakeMac, 'A0:AD:9F:17:64:85');
    expect(win.thumbnailPath, '/tmp/thumb.png');
    expect(win.hasSavedPassword, isTrue);
  });

  test('MobileAccountSession serializes and restores cleanly', () {
    const session = MobileAccountSession(
      host: '121.36.93.140',
      port: 9099,
      username: 'test2',
      accessToken: 'acc-123',
      refreshToken: 'ref-456',
      devices: [
        AccountDeviceEntry(
          deviceId: '587438370',
          name: 'DESKTOP-RC43HCL',
          platform: 'windows',
          publicKey: 'pk-win',
          online: true,
          presenceKnown: true,
          lastSeen: 1797086431,
        ),
      ],
    );
    final restored = MobileAccountSession.tryFromJsonString(
      session.toJsonString(),
    );
    expect(restored, isNotNull);
    expect(restored!.host, '121.36.93.140');
    expect(restored.port, 9099);
    expect(restored.username, 'test2');
    expect(restored.accessToken, 'acc-123');
    expect(restored.refreshToken, 'ref-456');
    expect(restored.devices.single.deviceId, '587438370');
  });

  testWidgets('Android SettingsPage hides desktop-only unavailable sections and avoids duplicate title', (tester) async {
    final container = ProviderContainer();
    addTearDown(container.dispose);
    container.read(farlinkControllerProvider.notifier).state = const FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: 'android',
          selfHosted: true,
          serverHost: '121.36.93.140',
          serverPort: 9099,
        ),
      ),
    );

    await tester.pumpWidget(
      UncontrolledProviderScope(
        container: container,
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: const SizedBox(width: 360, height: 740, child: SettingsPage()),
        ),
      ),
    );
    await tester.pumpAndSettle();

    expect(find.text('常规'), findsOneWidget);
    expect(find.text('网络'), findsOneWidget);
    expect(find.text('安全'), findsOneWidget);
    expect(find.text('键盘'), findsNothing);
    expect(find.text('外观模式'), findsOneWidget);
    expect(find.text('主题色'), findsOneWidget);
    expect(find.text('开机自动启动'), findsNothing);
    expect(find.text('桌面采集的休眠保护'), findsNothing);

    await tester.tap(find.text('安全'));
    await tester.pumpAndSettle();
    expect(find.text('受信任设备'), findsOneWidget);
    expect(find.text('允许同账号控制本设备'), findsNothing);
    expect(find.text('客户端锁定'), findsNothing);
    expect(find.text('登录后查看受信任设备'), findsOneWidget);
    expect(find.text('仅允许受信任设备连接'), findsNothing);
    expect(find.text('刷新'), findsNothing);

    await tester.tap(find.text('网络'));
    await tester.pumpAndSettle();
    expect(find.text('代理设置'), findsNothing);
    expect(find.text('使用自建信令服务器'), findsOneWidget);
  });

  test('trust list uses explicit account opt-in and rejects unrelated devices', () {
    final peer = {
      'device_id': 'peer',
      'public_key': 'key1',
      'alias': 'Desktop',
      'fingerprint': 'fp',
      'auto_trust_enabled': true,
    };
    final mesh = {
      'self_auto_trust_enabled': true,
      'peers': [
        peer,
        {...peer, 'auto_trust_enabled': false},
        {...peer, 'device_id': ''},
        {...peer, 'public_key': ''},
      ],
    };
    final td = MobileAccountClient.parseTrustedPeers(mesh).single;
    expect(td.name, 'Desktop');
    expect(td.fingerprint, 'fp');
    expect(td.source, 'account');
    expect(MobileAccountClient.parseTrustedPeers(
      {...mesh, 'self_auto_trust_enabled': false},
    ), isEmpty);
    expect(() => MobileAccountClient.parseTrustedPeers({'devices': [peer]}),
        throwsFormatException);
  });

  testWidgets('mobile trust view can retry and clears on logout', (tester) async {
    final controller = _PeerController();
    await tester.pumpWidget(ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: const SettingsPage(initialTab: 1),
      ),
    ));
    await tester.pumpAndSettle();
    expect(find.text('无法加载受信任设备'), findsOneWidget);
    await tester.tap(find.text('刷新'));
    await tester.pumpAndSettle();
    expect(controller.requests, 2);
    expect(find.text('MacBook Pro'), findsOneWidget);
    expect(find.text('11:22:33'), findsOneWidget);
    expect(find.bySemanticsLabel('移除信任设备'), findsNothing);
    controller.showAccount(false);
    await tester.pumpAndSettle();
    expect(find.text('MacBook Pro'), findsNothing);
    expect(find.text('登录后查看受信任设备'), findsOneWidget);
    expect(controller.requests, 2);
  });
}

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/mobile_account_client.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

void main() {
  test('default accent color is Glacier Blue and toast theme is top-center', () {
    expect(const FarlinkAppState().accentColor, FarlinkAccent.glacierBlue);
    final theme = buildFarlinkTheme(Brightness.light);
    expect(theme.colorScheme.primary, const Color(0xFF2563EB));
    expect(theme.primaryToastTheme.alignment, Alignment.topCenter);
    expect(theme.destructiveToastTheme.alignment, Alignment.topCenter);
    expect(theme.popoverTheme.reverseDuration, const Duration(milliseconds: 55));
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
    expect(find.text('安全'), findsNothing);
    expect(find.text('键盘'), findsNothing);
    expect(find.text('外观模式'), findsOneWidget);
    expect(find.text('主题色'), findsOneWidget);
    expect(find.text('开机自动启动'), findsNothing);
    expect(find.text('桌面采集的休眠保护'), findsNothing);

    await tester.tap(find.text('网络'));
    await tester.pumpAndSettle();
    expect(find.text('代理设置'), findsNothing);
    expect(find.text('使用自建信令服务器'), findsOneWidget);
  });
}

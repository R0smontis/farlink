import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/route_preferences.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/connect_dialogs.dart';
import 'package:farlink_app/ui/dialogs/device_preferences_dialog.dart';
import 'package:farlink_app/ui/dialogs/permission_guide_bar.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/split_home/all_devices_page.dart';
import 'package:farlink_app/ui/split_home/split_home_shell.dart';
import 'package:farlink_app/ui/split_home/split_home_sidebar.dart';
import 'package:farlink_app/ui/split_home/workspace_header.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _FixesTestController extends FarlinkController {
  _FixesTestController(FarlinkAppState initial) : super(autoStartCore: false, persistLocalUiPrefs: false) {
    state = initial;
  }

  final idConnects = <({String remoteId, String password, bool viewOnly})>[];
  final prefUpdates =
      <
        ({
          String deviceId,
          String connectionMode,
          String lanAddress,
          int lanPort,
          int? qualityPreset,
          int? targetFps,
        })
      >[];

  @override
  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    idConnects.add((
      remoteId: remoteId,
      password: password,
      viewOnly: viewOnly,
    ));
  }

  @override
  bool updateDevicePreferences({
    required DeviceEntry device,
    required String connectionMode,
    String lanAddress = '',
    int lanPort = 52888,
    int? qualityPreset,
    int? targetFps,
  }) {
    prefUpdates.add((
      deviceId: device.id,
      connectionMode: connectionMode,
      lanAddress: lanAddress,
      lanPort: lanPort,
      qualityPreset: qualityPreset,
      targetFps: targetFps,
    ));
    return true;
  }
}

Widget _wrap(Widget child, _FixesTestController ctrl) {
  return ProviderScope(
    overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
    child: ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      builder: (_, content) => FarlinkThemeScope(
        tokens: FarlinkTokens.forPalette(
          Brightness.light,
          FarlinkAccent.signalOrange,
        ),
        accent: FarlinkAccent.signalOrange,
        child: content ?? const SizedBox.shrink(),
      ),
      home: child,
    ),
  );
}

void main() {
  test('HDR route intent survives restart without changing legacy profiles or other devices', () {
    final prefs = RoutePreferences();
    const fallback = RouteQuality(0, 120);
    prefs.save('host-a', 'lan', const RouteQuality(0, 120, hdr: true));
    prefs.save('host-a', 'relay', const RouteQuality(3, 30, hdr: false));
    final restored = RoutePreferences()..load(prefs.toJson());
    expect(restored.quality('host-a', 'lan', fallback).hdr, isTrue);
    expect(restored.quality('host-a', 'relay', fallback).hdr, isFalse);
    expect(restored.quality('host-b', 'lan', fallback).hdr, isNull);
    expect(RouteQuality.parse({'preset': 0, 'fps': 120})?.hdr, isNull);
  });
  testWidgets(
    'PermissionGuideBar hides when all permissions granted and supports dismiss',
    (tester) async {
      final grantedFromJson = PermissionState.fromJson({
        'platform': 'macos',
        'screen_recording': true,
        'accessibility': true,
        'requires_permission_guide': true,
      });
      expect(grantedFromJson.allGranted, isTrue);
      expect(grantedFromJson.requiresGuide, isFalse);

      final ctrl = _FixesTestController(const FarlinkAppState());
      await tester.pumpWidget(
        _wrap(
          PermissionGuideBar(
            permissions: const PermissionState(
              platform: 'macos',
              screenRecording: true,
              accessibility: true,
              requiresGuide: true,
            ),
            onOpenScreenRecording: () {},
            onOpenAccessibility: () {},
          ),
          ctrl,
        ),
      );
      expect(find.text('被控需授予系统权限'), findsNothing);

      var dismissed = false;
      await tester.pumpWidget(
        _wrap(
          PermissionGuideBar(
            permissions: const PermissionState(
              platform: 'macos',
              screenRecording: false,
              accessibility: true,
              requiresGuide: true,
            ),
            onOpenScreenRecording: () {},
            onOpenAccessibility: () {},
            onDismiss: () => dismissed = true,
          ),
          ctrl,
        ),
      );
      expect(find.text('被控需授予系统权限'), findsOneWidget);
      await tester.tap(find.bySemanticsLabel('关闭权限提示'));
      await tester.pump();
      expect(dismissed, isTrue);
    },
  );

  testWidgets(
    'Offline LAN and account devices never appear as online in home views',
    (tester) async {
      tester.view.physicalSize = const Size(1000, 720);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _FixesTestController(
        const FarlinkAppState(
          selectedDeviceId: 'lan/10.0.0.5:52888',
          section: HomeSection.allDevices,
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(
              deviceId: '100000001',
              hostName: 'Local Mac',
              platform: 'macos',
              signalConnected: true,
              lanAvailable: true,
              lanListening: true,
            ),
            devices: [
              DeviceEntry(
                id: 'lan/10.0.0.5:52888',
                displayName: 'Offline LAN PC',
                lan: true,
                lanAddress: '10.0.0.5',
                lanPort: 52888,
                endpoint: '10.0.0.5:52888',
                online: false,
                presenceKnown: true,
                platform: 'windows',
              ),
              DeviceEntry(
                id: '200000002',
                displayName: 'Offline Account Mac',
                online: false,
                presenceKnown: true,
                platform: 'macos',
                fromAccount: true,
              ),
            ],
          ),
        ),
      );

      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();

      // In AllDevicesPage: local tile is active, offline LAN/account tiles are inactive.
      final allDeviceTiles = tester
          .widgetList<PlatformRoundedTile>(
            find.descendant(
              of: find.byType(AllDevicesPage),
              matching: find.byType(PlatformRoundedTile),
            ),
          )
          .toList();
      expect(allDeviceTiles.length, 3);
      expect(allDeviceTiles.first.active, isTrue);
      expect(allDeviceTiles.skip(1).every((t) => !t.active), isTrue);

      // Switch to deviceDetail: WorkspaceHeader must show 离线 and sidebar tile inactive.
      ctrl.selectDevice('lan/10.0.0.5:52888');
      await tester.pumpAndSettle();
      expect(
        find.descendant(
          of: find.byType(WorkspaceHeader),
          matching: find.text('在线'),
        ),
        findsNothing,
      );
      expect(
        find.descendant(
          of: find.byType(WorkspaceHeader),
          matching: find.text('离线'),
        ),
        findsOneWidget,
      );

      final sidebarTiles = tester
          .widgetList<PlatformRoundedTile>(
            find.descendant(
              of: find.byType(SplitHomeSidebar),
              matching: find.byType(PlatformRoundedTile),
            ),
          )
          .toList();
      // Sidebar lists only the two offline remote devices (both inactive).
      expect(sidebarTiles.length, 2);
      expect(sidebarTiles.every((t) => !t.active), isTrue);
    },
  );

  testWidgets('DevicePreferencesDialog saves selected mode preset and FPS', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(900, 700);
    tester.view.devicePixelRatio = 1.0;
    addTearDown(tester.view.reset);

    const device = DeviceEntry(
      id: '300000003',
      displayName: 'Office Mini',
      online: true,
      presenceKnown: true,
      platform: 'macos',
    );
    final ctrl = _FixesTestController(const FarlinkAppState());
    await tester.pumpWidget(
      _wrap(const DevicePreferencesDialog(device: device), ctrl),
    );
    await tester.pumpAndSettle();

    await tester.tap(find.text('中继'));
    await tester.pump();
    const qualities = ['标清', '高清', '超清', '原画', '原画+'];
    final centers = [
      for (final label in qualities) tester.getCenter(find.text(label)).dx,
    ];
    for (var i = 1; i < centers.length; i++) {
      expect(centers[i], greaterThan(centers[i - 1]));
      expect(centers[i] - centers[i - 1], closeTo(centers[1] - centers[0], 1));
    }
    await tester.ensureVisible(find.text('超清'));
    await tester.tap(find.text('超清'));
    await tester.pump();
    final hdrSwitch = find.byKey(const ValueKey('route-hdr'));
    await tester.ensureVisible(hdrSwitch);
    await tester.tap(hdrSwitch);
    await tester.pump();
    await tester.tap(find.text('120 fps'));
    await tester.pump();
    await tester.tap(find.text('保存'));
    await tester.pumpAndSettle();

    expect(ctrl.prefUpdates.single.deviceId, '300000003');
    expect(ctrl.prefUpdates.single.connectionMode, 'relay');
    expect(ctrl.deviceQuality(device, 'relay').fps, 120);
    expect(ctrl.deviceQuality(device, 'relay').preset, 2);
    expect(ctrl.deviceQuality(device, 'relay').bitrate, 14000000);
    expect(ctrl.deviceQuality(device, 'relay').hdr, isTrue);
    expect(ctrl.deviceQuality(device, 'lan').hdr, isNot(isTrue));
    expect(ctrl.deviceQuality(device, 'direct').hdr, isNot(isTrue));
    expect(ctrl.deviceQuality(device, 'direct').fps, 60);
    expect(ctrl.deviceQuality(device, 'lan').fps, 60);
  });
  testWidgets('device IP and custom rate, size and color survive route tab swaps', (tester) async {
    tester.view.physicalSize = const Size(420, 640);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    const device = DeviceEntry(id: 'profile', displayName: 'Room', platform: 'windows');
    final ctrl = _FixesTestController(const FarlinkAppState());
    await tester.pumpWidget(_wrap(const DevicePreferencesDialog(device: device), ctrl));
    await tester.pumpAndSettle();
    Future<void> tap(Finder target) async {
      await tester.ensureVisible(target);
      await tester.pumpAndSettle();
      await tester.tap(target);
      await tester.pumpAndSettle();
    }
    await tap(find.text('IPv6'));
    await tap(find.text('局域网画质'));
    await tap(find.byKey(const ValueKey('route-bitrate')));
    final rate = find.descendant(of: find.byKey(const ValueKey('route-custom-mbps')),
        matching: find.byType(EditableText));
    await tester.ensureVisible(rate);
    await tester.enterText(rate, '512');
    await tap(find.text('P2P画质'));
    expect(find.textContaining('自定义码率请输入'), findsOneWidget);
    await tester.enterText(rate, '67');
    await tap(find.text('2K'));
    await tap(find.text('自定义分辨率…'));
    Future<void> dimension(String name, String value) async {
      final field = find.descendant(of: find.byKey(ValueKey('size-$name')),
          matching: find.byType(EditableText));
      await tester.enterText(field, value);
      await tester.pumpAndSettle();
    }
    await dimension('宽', '1921');
    expect(tester.widget<ShadButton>(find.widgetWithText(ShadButton,'确定')).onPressed, isNull);
    await dimension('宽', '3440');
    await tap(find.text('确定'));
    expect(find.text('3440 × 1440'), findsOneWidget);
    await tap(find.text('自定义'));
    await tap(find.text('165'));
    await tap(find.byKey(const ValueKey('route-hdr')));
    await tap(find.text('普通色彩 4:2:0'));
    await tap(find.text('P2P画质'));
    await tap(find.text('局域网画质'));
    await tap(find.text('保存'));
    final profile = ctrl.deviceQuality(device, 'lan');
    expect(ctrl.deviceIpFamily(device), 6);
    expect((profile.fps, profile.customBps, profile.size), (165, 67000000, (3440, 1440)));
    expect((profile.trueColor, profile.hdr), (false, false));
    expect(ctrl.deviceQuality(device, 'direct').customBps, isNull);
  });


  testWidgets(
    'Trusted device connects without password while untrusted prompts dialog',
    (tester) async {
      tester.view.physicalSize = const Size(1000, 720);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _FixesTestController(
        const FarlinkAppState(
          selectedDeviceId: 'trusted-id',
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(
              deviceId: '100000001',
              platform: 'macos',
              signalConnected: true,
            ),
            trustedDevices: [
              TrustedDeviceEntry(
                publicKey: 'pk-1',
                fingerprint: 'SHA256:TEST',
                name: 'Manual Trusted',
                deviceId: 'manual-trusted-id',
                source: 'manual',
              ),
            ],
            devices: [
              DeviceEntry(
                id: 'trusted-id',
                displayName: 'My Account Mac',
                online: true,
                presenceKnown: true,
                platform: 'macos',
                fromAccount: true,
              ),
              DeviceEntry(
                id: 'manual-trusted-id',
                displayName: 'Manual Trusted',
                online: true,
                presenceKnown: true,
                platform: 'windows',
              ),
              DeviceEntry(
                id: 'untrusted-id',
                displayName: 'Stranger PC',
                online: true,
                presenceKnown: true,
                platform: 'windows',
              ),
            ],
          ),
        ),
      );

      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();

      // Same-account trusted device connects directly with empty password.
      await tester.tap(find.text('进入桌面'));
      await tester.pumpAndSettle();
      expect(find.byType(ConnectPasswordDialog), findsNothing);
      expect(ctrl.idConnects.last.remoteId, 'trusted-id');
      expect(ctrl.idConnects.last.password, '');

      // Manually trusted device also connects directly without password dialog.
      ctrl.selectDevice('manual-trusted-id');
      await tester.pumpAndSettle();
      await tester.tap(find.text('进入桌面'));
      await tester.pumpAndSettle();
      expect(find.byType(ConnectPasswordDialog), findsNothing);
      expect(ctrl.idConnects.last.remoteId, 'manual-trusted-id');
      expect(ctrl.idConnects.last.password, '');

      // Untrusted device must still prompt ConnectPasswordDialog.
      ctrl.selectDevice('untrusted-id');
      await tester.pumpAndSettle();
      await tester.tap(find.text('进入桌面'));
      await tester.pumpAndSettle();
      expect(find.byType(ConnectPasswordDialog), findsOneWidget);
      await tester.tap(find.text('取消'));
      await tester.pumpAndSettle();
    },
  );

  testWidgets(
    'Pop-out mode keeps SplitHomeShell in main window and renders session in FarlinkSessionApp',
    (tester) async {
      tester.view.physicalSize = const Size(1000, 720);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _FixesTestController(
        const FarlinkAppState(
          activeSessionId: 'peer-1',
          sessionViewId: 42,
          snapshot: CoreSnapshot(
            coreLoaded: true,
            local: LocalDeviceState(deviceId: 'self', platform: 'macos'),
            devices: [
              DeviceEntry(
                id: 'peer-1',
                displayName: 'Remote Studio',
                online: true,
                presenceKnown: true,
                platform: 'macos',
              ),
            ],
            sessions: [
              RemoteSessionState(
                remoteId: 'peer-1',
                displayName: 'Remote Studio',
                status: 'connected',
                traversal: 'direct',
                width: 1920,
                height: 1080,
              ),
            ],
          ),
        ),
      );

      // Main window with popOutSessions keeps SplitHomeShell mounted.
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(popOutSessions: true),
        ),
      );
      await tester.pumpAndSettle();
      expect(find.byType(SplitHomeShell), findsOneWidget);
      expect(find.byType(ControlDeviceView), findsNothing);

      // Secondary session view hosts ControlDeviceView.
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkSessionApp(),
        ),
      );
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.byType(ControlDeviceView), findsOneWidget);
      expect(find.text('Remote Studio'), findsWidgets);
    },
  );

  test(
    'resolveMainViewId skips phantom macOS implicit view and keeps sticky main view',
    () {
      // macOS startup before MainFlutterWindow attaches viewId 1: skip 0x0 implicit view.
      expect(
        resolveMainViewId(
          views: const [(viewId: 0, hasSize: false)],
          implicitViewId: 0,
          sessionViewId: null,
          preferExplicitView: true,
        ),
        isNull,
      );

      // macOS once MainFlutterWindow attaches viewId 1 (even before metrics arrive).
      expect(
        resolveMainViewId(
          views: const [
            (viewId: 0, hasSize: false),
            (viewId: 1, hasSize: false),
          ],
          implicitViewId: 0,
          sessionViewId: null,
          preferExplicitView: true,
        ),
        1,
      );

      // macOS session window race before sessionViewId updates stays on sticky viewId 1.
      expect(
        resolveMainViewId(
          views: const [
            (viewId: 0, hasSize: false),
            (viewId: 1, hasSize: true),
            (viewId: 2, hasSize: true),
          ],
          implicitViewId: 0,
          sessionViewId: null,
          preferExplicitView: true,
          stickyMainViewId: 1,
        ),
        1,
      );

      // macOS with active sessionViewId 2 keeps viewId 1 as main window.
      expect(
        resolveMainViewId(
          views: const [
            (viewId: 0, hasSize: false),
            (viewId: 1, hasSize: true),
            (viewId: 2, hasSize: true),
          ],
          implicitViewId: 0,
          sessionViewId: 2,
          preferExplicitView: true,
          stickyMainViewId: 1,
        ),
        1,
      );

      // macOS single-view fallback when implicit view has real metrics.
      expect(
        resolveMainViewId(
          views: const [(viewId: 0, hasSize: true)],
          implicitViewId: 0,
          sessionViewId: null,
          preferExplicitView: true,
        ),
        0,
      );

      // Windows binds main window to implicit view 0 even when session view 1 exists.
      expect(
        resolveMainViewId(
          views: const [
            (viewId: 0, hasSize: true),
            (viewId: 1, hasSize: true),
          ],
          implicitViewId: 0,
          sessionViewId: null,
          preferExplicitView: false,
        ),
        0,
      );
    },
  );
}

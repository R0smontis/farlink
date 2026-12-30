import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/dialogs/connect_dialogs.dart';
import 'package:farlink_app/ui/dialogs/connect_error_dialog.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:farlink_app/ui/session/floating_ball.dart';
import 'package:farlink_app/ui/session/remote_key_code.dart';
import 'package:farlink_app/ui/session/session_safety_popover.dart';
import 'package:farlink_app/ui/session/view_annotations.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/services.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _TestFarlinkController extends FarlinkController {
  _TestFarlinkController(FarlinkAppState initial)
    : super(autoStartCore: false) {
    state = initial;
  }

  ({String address, int port, String savedDeviceId, bool viewOnly})? lanAttempt;
  final mouseFlags = <int>[];
  final qualityRequests = <({int preset, int fps, int bps})>[];

  @override
  int sendSessionQualityRequest({required String remoteId, required int qualityPreset,
      required int targetFps, required int bitrateCapBps}) {
    qualityRequests.add((preset: qualityPreset, fps: targetFps, bps: bitrateCapBps));
    return 0;
  }

  @override
  void sendMouse({
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) {
    mouseFlags.add(actionFlag);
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
    lanAttempt = (
      address: address,
      port: port,
      savedDeviceId: savedDeviceId,
      viewOnly: viewOnly,
    );
  }
}

FarlinkAppState _sampleHomeState() {
  return const FarlinkAppState(
    selectedDeviceId: 'lan-win-pc',
    snapshot: CoreSnapshot(
      coreLoaded: true,
      local: LocalDeviceState(
        deviceId: '231726757',
        password: 'Abc123',
        platform: 'macos',
        signalConnected: true,
        signalStatus: 'connected',
        lanAvailable: true,
        lanListening: true,
        lanAddress: '192.168.1.20',
        lanPort: 52888,
        fingerprint: 'SHA256:DEMO1234567890ABCDEF',
      ),
      permissions: PermissionState(
        platform: 'macos',
        screenRecording: false,
        accessibility: true,
        requiresGuide: true,
      ),
      devices: [
        DeviceEntry(
          id: 'lan-win-pc',
          displayName: 'DESKTOP-GT3N1LB',
          lan: true,
          endpoint: '100.76.114.32:52888',
          lanAddress: '100.76.114.32',
          lanPort: 52888,
          online: true,
          presenceKnown: true,
          platform: 'windows',
          wakeMac: 'AA:BB:CC:DD:EE:FF',
        ),
        DeviceEntry(
          id: '518229001',
          displayName: 'Beta Cygni',
          online: false,
          presenceKnown: true,
          platform: 'macos',
        ),
      ],
    ),
  );
}

void main() {
  testWidgets(
    'SplitHome matches 01-home, 06-all-devices, 07-remote-assist, 08-favorites',
    (tester) async {
      tester.view.physicalSize = const Size(920, 680);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _TestFarlinkController(_sampleHomeState());
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();

      // 01-home: collapsible sidebar tree + device detail preview + toolbar + quick launch
      expect(find.text('我的设备'), findsOneWidget);
      expect(find.text('远程协助'), findsOneWidget);
      expect(find.text('进入桌面'), findsOneWidget);
      expect(find.text('文件传输'), findsOneWidget);
      expect(find.text('观看模式'), findsOneWidget);
      expect(find.text('快速启动'), findsOneWidget);
      expect(find.text('授予屏幕录制'), findsOneWidget);

      // 06-all-devices
      await tester.tap(find.text('全部设备'));
      await tester.pumpAndSettle();
      expect(find.text('添加你的其他设备'), findsNothing);
      expect(find.text('电脑'), findsOneWidget);
      expect(find.text('本机'), findsOneWidget);

      // 07-remote-assist
      await tester.tap(find.text('开始协助'));
      await tester.pumpAndSettle();
      expect(find.text('本设备'), findsOneWidget);
      expect(find.text('远控伙伴设备'), findsOneWidget);
      expect(find.text('复制并分享'), findsOneWidget);

      // 08-favorites-empty
      await tester.tap(find.text('收藏设备'));
      await tester.pumpAndSettle();
      expect(find.text('添加收藏设备'), findsOneWidget);
      expect(find.text('暂无收藏'), findsOneWidget);
    },
  );

  testWidgets(
    'Rejected read-only LAN session retries the endpoint without enabling control',
    (tester) async {
      const channel = MethodChannel('cn.farlink.app/native');
      final messenger = tester.binding.defaultBinaryMessenger;
      messenger.setMockMethodCallHandler(channel, (_) async => null);
      addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
      const session = RemoteSessionState(
        remoteId: 'lan/session',
        displayName: 'Test host',
        status: 'closed',
        credentialRejected: true,
        lanAddress: '192.0.2.101',
        lanPort: 53001,
        lanDeviceId: 'saved-device',
        watchOnly: true,
        viewOnlyLocked: true,
      );
      final ctrl = _TestFarlinkController(
        const FarlinkAppState(
          activeSessionId: 'lan/session',
          snapshot: CoreSnapshot(sessions: [session]),
        ),
      );
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      expect(find.text('身份验证失败'), findsOneWidget);
      await tester.tap(find.text('重新连接'));
      await tester.pumpAndSettle();
      final checkbox = tester.widget<ShadCheckbox>(
        find.ancestor(
          of: find.text('仅观看模式'),
          matching: find.byType(ShadCheckbox),
        ),
      );
      expect(checkbox.enabled, isFalse);
      expect(checkbox.value, isTrue);
      await tester.tap(find.text('以观看模式连接'));
      await tester.pumpAndSettle();
      expect(ctrl.lanAttempt, (
        address: '192.0.2.101',
        port: 53001,
        savedDeviceId: 'saved-device',
        viewOnly: true,
      ));
    },
  );

  testWidgets('Invalid LAN ports keep the unified field available for correction', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(1040, 840);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final ctrl = _TestFarlinkController(_sampleHomeState());
    await tester.pumpWidget(ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: const FarlinkApp(),
    ));
    await tester.pumpAndSettle();
    await tester.tap(find.text('开始协助'));
    await tester.pumpAndSettle();
    final input = find.byType(EditableText);
    for (final port in ['0', '65536', 'not a port']) {
      final value = '192.0.2.101:$port';
      await tester.enterText(input, value);
      await tester.pump();
      await tester.tap(find.text('连接'));
      await tester.pumpAndSettle();
      expect(tester.widget<EditableText>(input).controller.text, value);
      expect(find.byType(ConnectPasswordDialog), findsNothing);
      expect(find.text('端口号应为 1 到 65535 之间的整数'), findsOneWidget);
      expect(ctrl.lanAttempt, isNull);
    }
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('ConnectErrorDialog renders structured failure cause checklist', (
    tester,
  ) async {
    final report = ConnectErrorReport.forFailure(
      targetId: '518229001',
      credentialRejected: true,
      signalConnected: true,
      isLan: false,
    );

    await tester.pumpWidget(
      ShadApp(
        theme: buildFarlinkTheme(Brightness.light),
        home: Center(
          child: ConnectErrorDialog(report: report, onDismiss: () {}),
        ),
      ),
    );
    await tester.pumpAndSettle();

    expect(find.text('身份验证失败'), findsOneWidget);
    expect(report.reasons.length, greaterThanOrEqualTo(3));
    expect(find.text(report.reasons.first), findsOneWidget);
  });

  testWidgets(
    'Control center in the title bar opens a separate quality flyout',
    (tester) async {
      tester.view.physicalSize = const Size(920, 680);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      const session = RemoteSessionState(
        remoteId: '518229001',
        displayName: 'DESKTOP-GT3N1LB',
        status: 'connected',
        traversal: 'direct',
        width: 2560,
        height: 1440,
        fps: 60,
        gameMouseAvailable: false,
        hostMuteSupported: false,
        displayCount: 2,
      );
      final ctrl = _TestFarlinkController(
        const FarlinkAppState(
          activeSessionId: '518229001',
          snapshot: CoreSnapshot(coreLoaded: true, sessions: [session]),
        ),
      );

      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      expect(find.text('断开'), findsNothing);
      expect(find.text('直连'), findsNothing);
      expect(find.text('00:00:00'), findsWidgets);
      expect(find.byKey(const ValueKey('session-network-hud')), findsOneWidget);
      expect(find.text('控制中心'), findsOneWidget);
      expect(tester.getRect(find.text('控制中心')).right, greaterThan(860));
      await tester.tap(find.text('控制中心'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.text('原画'), findsNothing);
      expect(find.text('连接方式'), findsOneWidget);
      expect(find.text('退出远控'), findsOneWidget);
      expect(find.text('窗口'), findsOneWidget);
      await tester.tap(find.text('画质'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.text('原画'), findsOneWidget);
      expect(find.text('自定义帧率'), findsOneWidget);
      expect(find.text('真彩'), findsNothing);
      expect(find.text('HDR'), findsOneWidget);
      expect(find.text('使用安全中转连接'), findsNothing);
      expect(find.text('连接方式'), findsOneWidget);
      expect(find.text('窗口'), findsOneWidget);
      final main = tester.getRect(find.text('画质'));
      final flyout = tester.getRect(find.text('高清'));
      expect(flyout.right < main.left || flyout.left > main.right, isTrue);
      expect(tester.getRect(find.text('HDR')).bottom, lessThan(680));
      await tester.tap(find.text('高清'));
      await tester.pump();
      expect(ctrl.qualityRequests.last, (preset: 3, fps: -1, bps: 8000000));

      // Level 3 custom bitrate flyout: single 1-500 Mbps slider, no chip grid
      await tester.tap(find.text('自定义码率'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.text('启用自定义码率'), findsOneWidget);
      expect(find.byType(ShadSlider), findsOneWidget);
      expect(find.text('输入码率上限'), findsNothing);
      expect(find.text('200M'), findsNothing);

      await tester.tap(find.text('超清'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(ctrl.qualityRequests.last, (preset: 2, fps: -1, bps: 14000000));

      await tester.tap(find.text('更多'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.text('显示网络状态'), findsOneWidget);
      expect(find.text('常驻显示网络状态'), findsOneWidget);
      // HUD is visible by default; toggling hides then shows it.
      await tester.tap(find.text('显示网络状态'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.byKey(const ValueKey('session-network-hud')), findsNothing);
      await tester.tap(find.text('显示网络状态'));
      await tester.pump(const Duration(milliseconds: 120));
      expect(find.byKey(const ValueKey('session-network-hud')), findsOneWidget);

      // Dismiss Control Center before opening top-bar network popover.
      await tester.tapAt(const Offset(10, 10));
      await tester.pump(const Duration(milliseconds: 120));

      // Top-bar network icon opens the white anchored detailed popover.
      await tester.tap(find.byKey(const ValueKey('session-network-toggle')));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 250));
      expect(find.text('网络延时'), findsOneWidget);
      expect(find.text('平均延时'), findsOneWidget);
      expect(find.text('最高延时'), findsOneWidget);
      expect(find.text('复制全部信息'), findsOneWidget);
      await tester.tapAt(const Offset(10, 10));
      await tester.pump(const Duration(milliseconds: 200));
      await tester.tap(find.text('控制中心'));
      await tester.pump(const Duration(milliseconds: 200));

      // Reopen the flyout after checking the network overlay.
      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pump(const Duration(milliseconds: 200));
      await tester.tap(find.text('控制中心'));
      await tester.pump(const Duration(milliseconds: 200));
      await tester.tap(find.text('工具'));
      await tester.pump(const Duration(milliseconds: 200));
      expect(find.text('游戏排队提醒工具'), findsNothing);
      expect(find.text('文件传输'), findsOneWidget);
      expect(find.text('端口映射'), findsOneWidget);
      expect(find.text('启用观看模式'), findsNothing);
      expect(find.text('显示工具栏'), findsOneWidget);

      await tester.tap(find.text('文件传输'));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 250));
      expect(find.text('文件传输不可用'), findsOneWidget);
      expect(find.textContaining('当前核心或移动端未提供该接口'), findsOneWidget);
      expect(find.text('打开文件传输'), findsNothing);
      await tester.tap(find.text('关闭'));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 250));
      await tester.tap(find.text('控制中心'));
      await tester.pump(const Duration(milliseconds: 200));
      await tester.tap(find.text('工具'));
      await tester.pump(const Duration(milliseconds: 200));

      await tester.tap(find.text('端口映射'));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 250));
      expect(find.text('当前客户端不支持此功能'), findsOneWidget);
      expect(find.text('显示分辨率'), findsNothing);
      await tester.tap(find.text('关闭'));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 250));
      await tester.tap(find.text('控制中心'));
      await tester.pump(const Duration(milliseconds: 200));

      await tester.tap(find.text('显示画面 (2560×1440)'));
      await tester.pump(const Duration(milliseconds: 200));
      expect(find.text('超级屏'), findsOneWidget);
      expect(find.text('创建虚拟屏幕'), findsOneWidget);
      expect(find.text('暂不支持'), findsNWidgets(2));
      final beforeVirtualClick = ctrl.state;
      await tester.tap(find.text('创建虚拟屏幕'));
      await tester.pump(const Duration(milliseconds: 200));
      expect(ctrl.state, same(beforeVirtualClick));
      expect(find.text('缩放 100%（推荐）'), findsNothing);
      expect(find.text('显示器刷新率'), findsOneWidget);
      expect(find.text('不可用'), findsNWidgets(3));
      await tester.tap(find.text('主机显示缩放'));
      await tester.pump(const Duration(milliseconds: 200));
      expect(ctrl.state, same(beforeVirtualClick));
      expect(find.text('当前画面：2560 × 1440'), findsOneWidget);
      expect(find.text('其他分辨率'), findsNothing);
      expect(find.text('1920×1080'), findsNothing);
      await tester.tap(find.text('系统分辨率'));
      await tester.pump(const Duration(milliseconds: 200));
      expect(find.text('显示分辨率'), findsNothing);


      await tester.sendKeyEvent(LogicalKeyboardKey.escape);
      await tester.pump(const Duration(milliseconds: 200));
      expect(find.byType(ControlCenterMenu), findsNothing);

      // Video dimensions and a legacy count do not identify the displayed screen.
      expect(find.text('显示画面'), findsOneWidget);
      expect(find.text('显示屏 1'), findsNothing);
      expect(find.byIcon(LucideIcons.plus), findsNothing);

      // Top bar security shield opens Safety Status popover
      await tester.tap(find.byIcon(LucideIcons.shieldAlert));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 250));
      expect(find.byType(SessionSafetyPopover), findsOneWidget);
      expect(find.text('安全状态'), findsOneWidget);
      expect(find.text('防窥模式'), findsOneWidget);
      expect(find.text('被控静音'), findsOneWidget);
      expect(find.text('自动锁屏'), findsNothing);
    },
  );

  testWidgets(
    'Sidebar bottom opens unified Windows-style Settings page with 4 tabs',
    (tester) async {
      tester.view.physicalSize = const Size(1120, 760);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _TestFarlinkController(_sampleHomeState());
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();

      await tester.tap(find.text('设置'));
      await tester.pumpAndSettle();
      expect(find.byType(SettingsPage), findsOneWidget);
      expect(find.text('外观模式'), findsOneWidget);
      expect(find.text('主题色'), findsOneWidget);
      expect(find.text('当前：冰川蓝 · #2563EB'), findsOneWidget);
      expect(ctrl.state.accentColor, FarlinkAccent.glacierBlue);
      expect(
        FarlinkTokens.of(tester.element(find.byType(SettingsPage))).brandBlue,
        const Color(0xFF2563EB),
      );

      // Switch accent to 苍青 (#39C5BB) and appearance to 深色
      await tester.tap(find.bySemanticsLabel('苍青 #39C5BB'));
      await tester.pumpAndSettle();
      expect(ctrl.state.accentColor, FarlinkAccent.mikuTeal);
      expect(find.text('当前：苍青 · #39C5BB'), findsOneWidget);
      expect(
        FarlinkTokens.of(tester.element(find.byType(SettingsPage))).brandBlue,
        const Color(0xFF39C5BB),
      );

      await tester.tap(find.text('深色'));
      await tester.pumpAndSettle();
      expect(ctrl.state.themeMode, FarlinkThemeMode.dark);
      expect(
        FarlinkTokens.of(tester.element(find.byType(SettingsPage))).brandBlue,
        FarlinkTokens.forPalette(Brightness.dark, FarlinkAccent.mikuTeal).brandBlue,
      );

      expect(find.text('开机自动启动'), findsOneWidget);
      expect(find.text('传输文件存储路径'), findsOneWidget);

      await tester.tap(find.text('安全'));
      await tester.pumpAndSettle();
      expect(find.text('允许同账号控制本设备'), findsOneWidget);
      expect(find.text('客户端锁定'), findsOneWidget);

      await tester.tap(find.text('键盘'));
      await tester.pumpAndSettle();
      expect(find.text('仅控制端响应的快捷键'), findsOneWidget);
      expect(find.text('功能快捷键'), findsOneWidget);

      await tester.tap(find.text('网络'));
      await tester.pumpAndSettle();
      expect(find.text('代理设置'), findsOneWidget);
      expect(find.text('使用自建信令服务器'), findsOneWidget);
    },
  );

  testWidgets(
    'Narrow controls drill in and right-button release matches press',
    (tester) async {
      tester.view.physicalSize = const Size(375, 667);
      tester.view.devicePixelRatio = 1;
      addTearDown(tester.view.reset);
      const session = RemoteSessionState(
        remoteId: 'test',
        displayName: '测试主机',
        status: 'connected',
        width: 1920,
        height: 1080,
      );
      final ctrl = _TestFarlinkController(
        const FarlinkAppState(
          snapshot: CoreSnapshot(local: LocalDeviceState(platform: 'android')),
          activeSessionId: 'test',
          activeTextureId: 9,
          sessionOverrides: {'test': session},
        ),
      );
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      final gesture = await tester.startGesture(
        tester.getCenter(find.byType(Texture)),
        kind: PointerDeviceKind.mouse,
        buttons: kSecondaryButton,
      );
      await gesture.up();
      expect(ctrl.mouseFlags, [3, 4]);
      await tester.tap(find.text('操作'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('显示与画质'));
      await tester.pumpAndSettle();
      expect(find.text('高清'), findsOneWidget);
      expect(find.text('30 FPS'), findsOneWidget);
      expect(find.text('60 FPS'), findsOneWidget);
      expect(tester.takeException(), isNull);
    },
  );

  testWidgets('Actual size uses one physical pixel per source pixel', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(1280, 960);
    tester.view.devicePixelRatio = 2;
    addTearDown(tester.view.reset);
    const session = RemoteSessionState(
      remoteId: 'test',
      displayName: '屏幕',
      status: 'connected',
      width: 1920,
      height: 1080,
    );
    final ctrl = _TestFarlinkController(
      const FarlinkAppState(
        activeSessionId: 'test',
        activeTextureId: 9,
        snapshot: CoreSnapshot(coreLoaded: true, sessions: [session]),
      ),
    );
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pumpAndSettle();
    final texture = find.byType(Texture);
    expect(tester.getRect(texture).width, 640);
    await tester.tap(find.text('控制中心'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('窗口'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('实际大小 1:1'));
    await tester.pumpAndSettle();
    expect(tester.getRect(texture).width, 960);
    await tester.tap(find.text('自适应'));
    await tester.pumpAndSettle();
    expect(tester.getRect(texture).width, 640);
  });

  testWidgets(
    'Watching annotation draws locally and never sends pointer input',
    (tester) async {
      const session = RemoteSessionState(
        remoteId: 'test',
        displayName: '屏幕',
        status: 'connected',
        width: 1920,
        height: 1080,
        watchOnly: true,
        viewOnlyLocked: true,
      );
      final ctrl = _TestFarlinkController(
        const FarlinkAppState(
          activeSessionId: 'test',
          activeTextureId: 9,
          snapshot: CoreSnapshot(coreLoaded: true, sessions: [session]),
        ),
      );
      await tester.pumpWidget(
        ProviderScope(
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pumpAndSettle();
      expect(find.text('观看模式'), findsOneWidget);
      expect(find.text('只读观看'), findsNothing);
      await tester.tap(find.byIcon(LucideIcons.pencil));
      await tester.pumpAndSettle();
      expect(find.byIcon(LucideIcons.eraser), findsOneWidget);
      final surface = find.byType(ViewAnnotationSurface);
      final model = tester.widget<ViewAnnotationSurface>(surface).model;
      var paints = 0;
      void changed() => paints++;
      model.addListener(changed);
      await tester.drag(surface, const Offset(48, 35));
      await tester.pumpAndSettle();
      expect(ctrl.mouseFlags, isEmpty);
      expect(paints, greaterThan(1));
      final drawn = paints;
      await tester.tap(find.byIcon(LucideIcons.eraser));
      expect(paints, drawn + 1);
      model.removeListener(changed);
      await tester.tap(find.byIcon(LucideIcons.pencil));
      await tester.pumpAndSettle();
      expect(find.byIcon(LucideIcons.eraser), findsNothing);
    },
  );

  testWidgets(
    'Control center submenus align top row with parent and cascade in one direction when space permits',
    (tester) async {
      tester.view.physicalSize = const Size(1280, 800);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      const session = RemoteSessionState(
        remoteId: '518229001',
        displayName: 'DESKTOP-GT3N1LB',
        status: 'connected',
        traversal: 'direct',
        width: 2560,
        height: 1440,
        fps: 60,
        gameMouseAvailable: false,
        hostMuteSupported: false,
      );
      final ctrl = _TestFarlinkController(
        const FarlinkAppState(
          activeSessionId: '518229001',
          snapshot: CoreSnapshot(coreLoaded: true, sessions: [session]),
        ),
      );

      // 1) Top-right Control Center button: cascades leftward, aligning first row with parent row
      await tester.pumpWidget(
        ProviderScope(
          key: const ValueKey('cc-right-align'),
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
          child: const FarlinkApp(),
        ),
      );
      await tester.pump(const Duration(milliseconds: 120));

      await tester.tap(find.text('控制中心'));
      await tester.pump(const Duration(milliseconds: 120));

      await tester.tap(find.text('画质'));
      await tester.pump(const Duration(milliseconds: 120));
      final qualityParent = tester.getRect(find.text('画质'));
      final qualityFirstChild = tester.getRect(find.text('原画+'));
      expect((qualityFirstChild.top - qualityParent.top).abs(), lessThan(3.0));
      expect(qualityFirstChild.right, lessThan(qualityParent.left));

      await tester.tap(find.text('自定义码率'));
      await tester.pump(const Duration(milliseconds: 120));
      final customParent = tester.getRect(find.text('自定义码率'));
      final customFirstChild = tester.getRect(find.text('启用自定义码率'));
      expect((customFirstChild.top - customParent.top).abs(), lessThan(3.0));
      expect(customFirstChild.right, lessThan(customParent.left));

      await tester.tap(find.text('更多'));
      await tester.pump(const Duration(milliseconds: 120));
      final moreParent = tester.getRect(find.text('更多'));
      final moreFirstChild = tester.getRect(find.text('显示网络状态'));
      expect((moreFirstChild.top - moreParent.top).abs(), lessThan(3.0));
      expect(moreFirstChild.right, lessThan(moreParent.left));

      // 2) Left-edge floating ball anchor: cascades consistently rightward
      final ctrl2 = _TestFarlinkController(
        const FarlinkAppState(
          activeSessionId: '518229001',
          snapshot: CoreSnapshot(coreLoaded: true, sessions: [session]),
        ),
      );
      await tester.pumpWidget(
        ProviderScope(
          key: const ValueKey('cc-left-ball'),
          overrides: [farlinkControllerProvider.overrideWith((_) => ctrl2)],
          child: ShadApp(
            theme: buildFarlinkTheme(Brightness.light),
            builder: (_, inner) => FarlinkThemeScope(
              tokens: FarlinkTokens.light,
              accent: FarlinkAccent.signalOrange,
              child: inner!,
            ),
            home: Stack(
              children: [
                Positioned.fill(
                  child: ControlCenterMenu(
                    anchor: const Rect.fromLTWH(16, 120, 44, 44),
                    fromBall: true,
                    onClose: () {},
                    onZoom: (_) {},
                    actualSize: false,
                    onActualSize: (_) {},
                    pinnedToolbar: false,
                    onTogglePinnedToolbar: () {},
                    fullscreenBallHidden: false,
                    onToggleFullscreenBall: () {},
                  ),
                ),
              ],
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();

      await tester.tap(find.text('画质'));
      await tester.pumpAndSettle();
      final ballQuality = tester.getRect(find.text('画质'));
      final ballQualityChild = tester.getRect(find.text('原画+'));
      final qualityPanel = find.ancestor(of: find.text('原画+'), matching: find.byType(SingleChildScrollView)).first;
      final qualityScroll = tester.state<ScrollableState>(find.descendant(of: qualityPanel, matching: find.byType(Scrollable)).first);
      final qualityRect = tester.getRect(qualityPanel);
      final screenHeight = tester.view.physicalSize.height / tester.view.devicePixelRatio;
      if (qualityRect.bottom < screenHeight - 9 && qualityScroll.position.maxScrollExtent == 0) {
        expect((ballQualityChild.top - ballQuality.top).abs(), lessThan(3.0));
      } else {
        expect(qualityRect.bottom, closeTo(screenHeight - 8, 1));
        expect(ballQualityChild.top, lessThanOrEqualTo(ballQuality.top + 3));
      }
      expect(ballQualityChild.left, greaterThan(ballQuality.right));

      await tester.tap(find.text('自定义码率'));
      await tester.pumpAndSettle();
      final ballCustom = tester.getRect(find.text('自定义码率'));
      final ballCustomChild = tester.getRect(find.text('启用自定义码率'));
      expect((ballCustomChild.top - ballCustom.top).abs(), lessThan(3.0));
      expect(ballCustomChild.left, greaterThan(ballCustom.right));
    },
  );

  testWidgets(
    'FloatingBallOverlay renders theme-reactive FarlinkLogoMark and opens menu on tap',
    (tester) async {
      var openCount = 0;

      Widget buildHarness(FarlinkAccent accent) {
        final tokens = FarlinkTokens.forPalette(Brightness.light, accent);
        return ShadApp(
          theme: buildFarlinkTheme(Brightness.light, accent: accent),
          builder: (_, inner) => FarlinkThemeScope(
            tokens: tokens,
            accent: accent,
            child: inner!,
          ),
          home: Stack(
            children: [
              FloatingBallOverlay(onOpen: (_) => openCount++),
            ],
          ),
        );
      }

      await tester.pumpWidget(buildHarness(FarlinkAccent.signalOrange));
      await tester.pumpAndSettle();

      expect(find.byType(FarlinkLogoMark), findsOneWidget);
      expect(find.byIcon(LucideIcons.slidersHorizontal), findsNothing);
      final orangeMark = tester.widget<FarlinkLogoMark>(
        find.byType(FarlinkLogoMark),
      );
      expect(orangeMark.monochrome, isFalse);

      await tester.tap(find.byType(FarlinkLogoMark));
      await tester.pumpAndSettle();
      expect(openCount, 1);

      await tester.pumpWidget(buildHarness(FarlinkAccent.mikuTeal));
      await tester.pumpAndSettle();
      expect(find.byType(FarlinkLogoMark), findsOneWidget);
    },
  );

  test('Physical keys produce protocol virtual-key codes', () {
    expect(remoteKeyCode(PhysicalKeyboardKey.keyA), 0x41);
    expect(remoteKeyCode(PhysicalKeyboardKey.tab), 0x09);
    expect(remoteKeyCode(PhysicalKeyboardKey.altLeft), 0xa4);
    expect(remoteKeyCode(PhysicalKeyboardKey.metaRight), 0x5c);
    expect(remoteKeyCode(PhysicalKeyboardKey.numpad0), 0x60);
    expect(remoteKeyCode(PhysicalKeyboardKey.audioVolumeUp), 0xaf);
    expect(remoteKeyCode(PhysicalKeyboardKey.power), isNull);
  });
}

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/split_home/mobile_home_shell.dart';
import 'package:farlink_app/ui/split_home/settings_page.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _MobileTestController extends FarlinkController {
  _MobileTestController({
    String platform = 'android',
    bool saveRemotePreviews = true,
    String remotePreviewSource = 'wallpaper',
    List<DeviceEntry> devices = const [],
    RemoteSessionState? activeSession,
  }) : super(autoStartCore: false) {
    final sessionId = activeSession?.remoteId;
    state = FarlinkAppState(
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: LocalDeviceState(
          platform: platform,
          deviceId: '100000001',
          signalConnected: true,
          signalStatus: 'connected',
          saveRemotePreviews: saveRemotePreviews,
          reportedRemotePreviewSource: remotePreviewSource,
        ),
        devices: devices,
      ),
      activeSessionId: sessionId,
      activeTextureId: activeSession != null ? 42 : null,
      sessionOverrides: activeSession != null
          ? {activeSession.remoteId: activeSession}
          : const {},
    );
  }

  final List<({int flag, double x, double y, double wheel})> mouseEvents = [];
  final List<String> previewSourceWrites = [];

  @override
  void sendMouse({
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) {
    mouseEvents.add((flag: actionFlag, x: normX, y: normY, wheel: wheelY));
  }

  @override
  bool setRemotePreviewSource(String source) {
    if (source != 'wallpaper' && source != 'screenshot') return false;
    previewSourceWrites.add(source);
    final cur = state.snapshot;
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: cur.coreLoaded,
        local: LocalDeviceState(
          platform: cur.local.platform,
          deviceId: cur.local.deviceId,
          signalConnected: cur.local.signalConnected,
          signalStatus: cur.local.signalStatus,
          saveRemotePreviews: cur.local.savedRemotePreviews,
          reportedRemotePreviewSource: source,
        ),
        devices: cur.devices,
      ),
    );
    return true;
  }

  @override
  void setAudioMuted(bool muted) {
    final s = state.activeSession;
    if (s == null) return;
    state = state.copyWith(
      sessionOverrides: {
        ...state.sessionOverrides,
        s.remoteId: s.copyWith(audioMuted: muted),
      },
    );
  }
}

Widget _wrap(FarlinkController ctrl, Widget child) {
  return ProviderScope(
    overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
    child: ShadApp(
      theme: buildFarlinkTheme(Brightness.light),
      darkTheme: buildFarlinkTheme(Brightness.dark),
      home: child,
    ),
  );
}

void main() {
  testWidgets(
    'Mobile device card: tapping left preview connects directly, tapping right opens details',
    (tester) async {
      final device = const DeviceEntry(
        id: '587438370',
        displayName: 'Alpha Lyrae',
        hostName: 'Alpha Lyrae',
        platform: 'windows',
        online: true,
        presenceKnown: true,
      );
      final ctrl = _MobileTestController(devices: [device]);
      final connected = <String>[];

      await tester.pumpWidget(
        _wrap(
          ctrl,
          MobileHomeShell(
            onConnectDevice: (d, {bool viewOnly = false}) async {
              connected.add('${d.id}:$viewOnly');
            },
            onConnectPartner: (_) {},
            onOpenLanConnect: () {},
            onOpenAccount: () {},
            onOpenTrusted: () {},
            onFileTransfer: (_) {},
            onPortForward: (_) {},
            onOpenMoreTools: (_) {},
            onAddQuickLaunch: (_) {},
            onShowDeviceInfo: (_, __) {},
            onRenameDevice: (_) {},
            onDeleteDevice: (_) {},
            onAddFavorite: () {},
            onOpenAbout: () {},
          ),
        ),
      );
      await tester.pumpAndSettle();

      // Tap left preview thumbnail -> direct remote control connect
      final previewButton = find.byKey(
        const ValueKey('mobile-preview-connect-587438370'),
      );
      expect(previewButton, findsOneWidget);
      await tester.tap(previewButton);
      await tester.pumpAndSettle();
      expect(connected, ['587438370:false']);

      // Tap right device name -> opens device detail sub-view
      await tester.tap(find.text('Alpha Lyrae'));
      await tester.pumpAndSettle();
      expect(find.text('进入桌面'), findsOneWidget);
      expect(connected.length, 1);
    },
  );

  testWidgets(
    'Android ControlDeviceView enters immersive landscape, shows right toolbar, supports 2-finger scroll & pinch zoom',
    (tester) async {
      final chromeCalls = <MethodCall>[];
      tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        SystemChannels.platform,
        (call) async {
          chromeCalls.add(call);
          return null;
        },
      );
      addTearDown(() {
        tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
          SystemChannels.platform,
          null,
        );
      });

      await tester.binding.setSurfaceSize(const Size(840, 390));
      addTearDown(() => tester.binding.setSurfaceSize(null));

      final ctrl = _MobileTestController(
        activeSession: const RemoteSessionState(
          remoteId: '587438370',
          displayName: 'DESKTOP-WIN',
          status: 'connected',
          traversal: 'lan',
          width: 1920,
          height: 1080,
          platform: 'windows',
          audioMuted: false,
        ),
      );

      await tester.pumpWidget(_wrap(ctrl, const ControlDeviceView()));
      await tester.pump();

      // Verify landscape orientation + immersiveSticky requested on mount
      expect(
        chromeCalls.any(
          (c) =>
              c.method == 'SystemChrome.setPreferredOrientations' &&
              (c.arguments as List).contains('DeviceOrientation.landscapeLeft'),
        ),
        isTrue,
      );
      expect(
        chromeCalls.any(
          (c) =>
              c.method == 'SystemChrome.setEnabledSystemUIMode' &&
              c.arguments == 'SystemUiMode.immersiveSticky',
        ),
        isTrue,
      );

      // Right-side toolbar items visible (no desktop top bar "控制中心")
      expect(find.text('操作'), findsOneWidget);
      expect(find.text('键盘'), findsOneWidget);
      expect(find.text('显示桌面'), findsOneWidget);
      expect(find.text('控制中心'), findsNothing);

      // Two-finger parallel vertical & horizontal swipe -> remote mouse wheel (flags 7 & 8)
      final g1 = await tester.startGesture(
        const Offset(300, 200),
        kind: PointerDeviceKind.touch,
      );
      final g2 = await tester.startGesture(
        const Offset(360, 200),
        kind: PointerDeviceKind.touch,
      );
      await tester.pump(const Duration(milliseconds: 20));
      await g1.moveBy(const Offset(24, 32));
      await g2.moveBy(const Offset(24, 32));
      await tester.pump(const Duration(milliseconds: 20));
      await g1.moveBy(const Offset(18, 24));
      await g2.moveBy(const Offset(18, 24));
      await tester.pump(const Duration(milliseconds: 20));
      await g1.up();
      await g2.up();
      await tester.pump();

      expect(ctrl.mouseEvents.any((e) => e.flag == 7), isTrue);
      expect(ctrl.mouseEvents.any((e) => e.flag == 8), isTrue);

      // Two-finger pinch apart -> zoom viewport and show reset zoom pill
      final p1 = await tester.startGesture(
        const Offset(320, 195),
        kind: PointerDeviceKind.touch,
      );
      final p2 = await tester.startGesture(
        const Offset(400, 195),
        kind: PointerDeviceKind.touch,
      );
      await tester.pump(const Duration(milliseconds: 20));
      await p1.moveBy(const Offset(-40, 0));
      await p2.moveBy(const Offset(40, 0));
      await tester.pump(const Duration(milliseconds: 20));
      await p1.up();
      await p2.up();
      await tester.pump();

      expect(find.text('点击复位'), findsOneWidget);
      expect(find.text('重置缩放'), findsOneWidget);

      // Tap reset zoom pill -> returns to 100%
      await tester.tap(find.text('点击复位'));
      await tester.pump();
      expect(find.text('点击复位'), findsNothing);

      // Open right-side drawer -> audio toggle, touch/trackpad switch, network HUD toggle
      await tester.tap(find.text('操作'));
      await tester.pumpAndSettle();
      expect(find.text('声音'), findsOneWidget);
      expect(find.text('屏幕触控'), findsOneWidget);
      expect(find.text('鼠标指针'), findsOneWidget);

      // Unmount restores orientations & edgeToEdge
      await tester.pumpWidget(const SizedBox.shrink());
      await tester.pump();
      expect(
        chromeCalls.any(
          (c) =>
              c.method == 'SystemChrome.setEnabledSystemUIMode' &&
              c.arguments == 'SystemUiMode.edgeToEdge',
        ),
        isTrue,
      );
    },
  );

  testWidgets(
    'Preview source setting defaults to wallpaper and switches to live screenshot on mobile and desktop',
    (tester) async {
      final ctrl = _MobileTestController(
        platform: 'android',
        saveRemotePreviews: true,
        remotePreviewSource: 'wallpaper',
      );
      await tester.pumpWidget(_wrap(ctrl, const SettingsPage()));
      await tester.pumpAndSettle();

      expect(find.text('保存远端桌面预览图'), findsOneWidget);
      expect(find.text('桌面壁纸（默认）'), findsOneWidget);
      expect(find.text('实时画面截图'), findsOneWidget);

      await tester.tap(find.text('实时画面截图'));
      await tester.pumpAndSettle();
      expect(ctrl.previewSourceWrites, ['screenshot']);
      expect(ctrl.state.configuredRemotePreviewSource, 'screenshot');

      await tester.tap(find.text('桌面壁纸（默认）'));
      await tester.pumpAndSettle();
      expect(ctrl.previewSourceWrites, ['screenshot', 'wallpaper']);
      expect(ctrl.state.configuredRemotePreviewSource, 'wallpaper');
    },
  );
}

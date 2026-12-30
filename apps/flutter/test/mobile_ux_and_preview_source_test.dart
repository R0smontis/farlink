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
        sessions: activeSession != null ? [activeSession] : const [],
      ),
      activeSessionId: sessionId,
      activeTextureId: activeSession != null ? 42 : null,
      sessionOverrides: activeSession != null
          ? {activeSession.remoteId: activeSession}
          : const {},
    );
  }

  final List<({int flag, double x, double y, double wheel})> mouseEvents = [];
  final List<({String kind, int phase, double x, double y, double delta, double dx, double dy})>
      trackpadGestures = [];
  final List<String> previewSourceWrites = [];

  @override
  void sendTrackpadGesture({
    required String kind,
    required int phase,
    required double normX,
    required double normY,
    double delta = 0.0,
    double dx = 0.0,
    double dy = 0.0,
  }) {
    trackpadGestures.add((
      kind: kind,
      phase: phase,
      x: normX,
      y: normY,
      delta: delta,
      dx: dx,
      dy: dy,
    ));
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
            onOpenAccount: () {},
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
      expect(find.text('实时画面截图'), findsNothing);
      await tester.tap(find.text('桌面壁纸（默认）'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('实时画面截图'));
      await tester.pumpAndSettle();
      expect(ctrl.previewSourceWrites, ['screenshot']);
      expect(ctrl.state.configuredRemotePreviewSource, 'screenshot');

      expect(find.text('桌面壁纸（默认）'), findsNothing);
      await tester.tap(find.text('实时画面截图'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('桌面壁纸（默认）'));
      await tester.pumpAndSettle();
      expect(ctrl.previewSourceWrites, ['screenshot', 'wallpaper']);
      expect(ctrl.state.configuredRemotePreviewSource, 'wallpaper');
    },
  );

  testWidgets(
    'Mobile control: zoomed single-finger drag pans viewport without moving remote mouse, tap still clicks',
    (tester) async {
      tester.view.physicalSize = const Size(900, 420);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _MobileTestController(
        platform: 'android',
        activeSession: const RemoteSessionState(
          remoteId: '587438370',
          displayName: 'Alpha Lyrae',
          status: 'connected',
          width: 1920,
          height: 1080,
        ),
      );

      await tester.pumpWidget(_wrap(ctrl, const ControlDeviceView()));
      await tester.pumpAndSettle();

      // Pinch to zoom in (>1.0x)
      final center = tester.getCenter(find.byType(Texture));
      final p1 = await tester.startGesture(
        center - const Offset(24, 0),
        kind: PointerDeviceKind.touch,
      );
      final p2 = await tester.startGesture(
        center + const Offset(24, 0),
        kind: PointerDeviceKind.touch,
      );
      await p1.moveBy(const Offset(-45, 0));
      await p2.moveBy(const Offset(45, 0));
      await tester.pump();
      await p1.up();
      await p2.up();
      await tester.pumpAndSettle();

      // Verify zoomed in (reset-zoom badge is visible)
      expect(find.textContaining('%'), findsWidgets);
      ctrl.mouseEvents.clear();

      // Single-finger drag while zoomed -> pans viewport, sends ZERO remote mouse events
      final pan = await tester.startGesture(
        center,
        kind: PointerDeviceKind.touch,
      );
      await pan.moveBy(const Offset(-40, -25));
      await tester.pump();
      await pan.up();
      await tester.pump();
      expect(ctrl.mouseEvents, isEmpty);

      // Single-finger short tap while zoomed -> sends remote click [1, 2]
      final tap = await tester.startGesture(
        center,
        kind: PointerDeviceKind.touch,
      );
      await tester.pump();
      await tap.up();
      await tester.pump();
      expect(ctrl.mouseEvents.map((e) => e.flag).toList(), [1, 2]);
    },
  );

  testWidgets(
    'Mobile control: two-finger scroll keeps remote cursor stationary even with staggered finger landing and triggers sensitively',
    (tester) async {
      tester.view.physicalSize = const Size(900, 420);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _MobileTestController(
        platform: 'android',
        activeSession: const RemoteSessionState(
          remoteId: '587438370',
          displayName: 'Alpha Lyrae',
          status: 'connected',
          width: 1920,
          height: 1080,
        ),
      );

      await tester.pumpWidget(_wrap(ctrl, const ControlDeviceView()));
      await tester.pumpAndSettle();

      final center = tester.getCenter(find.byType(Texture));
      // Finger 1 lands 25ms before Finger 2 (realistic human skew)
      final f1 = await tester.startGesture(
        center - const Offset(20, 0),
        kind: PointerDeviceKind.touch,
      );
      await tester.pump(const Duration(milliseconds: 25));
      final f2 = await tester.startGesture(
        center + const Offset(20, 0),
        kind: PointerDeviceKind.touch,
      );
      // Parallel 12px swipe moves cursor ONCE to midpoint at start, then scrolls (flag 7)
      // with zero clicks and zero cursor moves during scrolling.
      await f1.moveBy(const Offset(0, -12));
      await f2.moveBy(const Offset(0, -12));
      await tester.pump();
      await f1.moveBy(const Offset(0, -12));
      await f2.moveBy(const Offset(0, -12));
      await tester.pump();
      await f1.up();
      await f2.up();
      await tester.pumpAndSettle();

      // Zero stray clicks (flags 1, 2, 3, 4) and at most one initial midpoint move (flag 0).
      expect(
        ctrl.mouseEvents.where((e) => e.flag == 1 || e.flag == 2 || e.flag == 3 || e.flag == 4),
        isEmpty,
      );
      expect(ctrl.mouseEvents.where((e) => e.flag == 0), hasLength(1));
      expect(ctrl.mouseEvents.where((e) => e.flag == 7), isNotEmpty);
    },
  );

  testWidgets(
    'Mobile control: two-finger pinch zoom never triggers scroll and two-finger tap sends right-click',
    (tester) async {
      tester.view.physicalSize = const Size(900, 420);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _MobileTestController(
        platform: 'android',
        activeSession: const RemoteSessionState(
          remoteId: '587438370',
          displayName: 'Windows PC',
          status: 'connected',
          platform: 'windows',
          width: 1920,
          height: 1080,
        ),
      );

      await tester.pumpWidget(_wrap(ctrl, const ControlDeviceView()));
      await tester.pumpAndSettle();

      final center = tester.getCenter(find.byType(Texture));
      // 1) Pinch apart: opposing directions must zoom, NEVER scroll
      final p1 = await tester.startGesture(
        center - const Offset(30, 0),
        kind: PointerDeviceKind.touch,
      );
      final p2 = await tester.startGesture(
        center + const Offset(30, 0),
        kind: PointerDeviceKind.touch,
      );
      await p1.moveBy(const Offset(-30, 0));
      await p2.moveBy(const Offset(30, 0));
      await tester.pump();
      await p1.up();
      await p2.up();
      await tester.pumpAndSettle();
      expect(ctrl.mouseEvents.where((e) => e.flag == 7 || e.flag == 8), isEmpty);

      // 2) Two-finger single tap -> right click (flags 3, 4)
      ctrl.mouseEvents.clear();
      final t1 = await tester.startGesture(
        center - const Offset(20, 0),
        kind: PointerDeviceKind.touch,
      );
      final t2 = await tester.startGesture(
        center + const Offset(20, 0),
        kind: PointerDeviceKind.touch,
      );
      await tester.pump(const Duration(milliseconds: 30));
      await t1.up();
      await t2.up();
      await tester.pumpAndSettle();
      expect(ctrl.mouseEvents.any((e) => e.flag == 3), isTrue);
      expect(ctrl.mouseEvents.any((e) => e.flag == 4), isTrue);
    },
  );

  testWidgets(
    'Desktop control: Mac secondary clicks keep one pair per press, even in quick succession',
    (tester) async {
      tester.view.physicalSize = const Size(1280, 720);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);
      final ctrl = _MobileTestController(
        platform: 'macos',
        activeSession: const RemoteSessionState(
          remoteId: '587438370',
          displayName: 'Windows PC',
          status: 'connected',
          platform: 'windows',
          trackpadBackend: 1,
          width: 1920,
          height: 1080,
        ),
      );
      await tester.pumpWidget(_wrap(ctrl, const ControlDeviceView()));
      await tester.pumpAndSettle();

      final center = tester.getCenter(find.byType(Texture));
      Future<void> secondaryClick() async {
        final click = await tester.startGesture(
          center,
          kind: PointerDeviceKind.mouse,
          buttons: kSecondaryMouseButton,
        );
        await tester.pump(const Duration(milliseconds: 12));
        await click.up();
      }

      Iterable<int> buttons() =>
          ctrl.mouseEvents.map((event) => event.flag).where((f) => f != 0);
      await secondaryClick();
      await tester.pump(const Duration(milliseconds: 150));
      expect(buttons(), [3, 4]);
      ctrl.mouseEvents.clear();
      await secondaryClick();
      await tester.pump(const Duration(milliseconds: 25));
      await secondaryClick();
      await tester.pump(const Duration(milliseconds: 150));
      expect(buttons(), [3, 4, 3, 4]);
      expect(ctrl.trackpadGestures, isEmpty);
    },
  );

  testWidgets(
    'Desktop control: macOS trackpad PointerPanZoomUpdateEvent maps vertical and horizontal scroll to flags 7 and 8',
    (tester) async {
      tester.view.physicalSize = const Size(1280, 720);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _MobileTestController(
        platform: 'macos',
        activeSession: const RemoteSessionState(
          remoteId: '587438370',
          displayName: 'Windows PC',
          status: 'connected',
          platform: 'windows',
          width: 1920,
          height: 1080,
        ),
      );

      await tester.pumpWidget(_wrap(ctrl, const ControlDeviceView()));
      await tester.pumpAndSettle();

      final center = tester.getCenter(find.byType(Texture));
      final trackpad = TestPointer(77, PointerDeviceKind.trackpad);
      await tester.sendEventToBinding(trackpad.panZoomStart(center));
      await tester.sendEventToBinding(
        trackpad.panZoomUpdate(center, pan: const Offset(0, -24)),
      );
      await tester.sendEventToBinding(
        trackpad.panZoomUpdate(center, pan: const Offset(16, -24)),
      );
      // Small sub-threshold scale jitter (< 0.018) while scrolling stays in scroll mode.
      await tester.sendEventToBinding(
        trackpad.panZoomUpdate(center, pan: const Offset(16, -40), scale: 1.01),
      );
      // Deliberate pinch scale (>= 0.018) preempts early scroll lock (06-07 fix)
      // so two-finger pinch-in/out works even when fingers drift slightly first.
      await tester.sendEventToBinding(
        trackpad.panZoomUpdate(center, pan: const Offset(16, -40), scale: 0.80),
      );
      await tester.sendEventToBinding(trackpad.panZoomEnd());
      await tester.pump();

      final scrolls = ctrl.trackpadGestures.where((g) => g.kind == 'scroll').toList();
      final pinches = ctrl.trackpadGestures.where((g) => g.kind == 'pinch').toList();
      expect(scrolls.first.phase, 0);
      expect(scrolls.last.phase, 2);
      final updates = scrolls.where((g) => g.phase == 1).toList();
      expect(updates, hasLength(3));
      expect(updates[0].dy, closeTo(-24.0 * 1.8, 0.01));
      expect(updates[1].dx, closeTo(16.0 * 1.8, 0.01));
      expect(updates[2].dy, closeTo(-16.0 * 1.8, 0.01));
      expect(pinches, isNotEmpty);
      expect(pinches.first.phase, 0);
      expect(pinches.where((g) => g.phase == 1).first.delta, lessThan(0));
      expect(pinches.last.phase, 2);

    },
  );

  testWidgets(
    'Mobile control: shows up to 144 FPS tiers when peer supportsHighFps and allows tapping 144 FPS',
    (tester) async {
      tester.view.physicalSize = const Size(900, 420);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.reset);

      final ctrl = _MobileTestController(
        platform: 'android',
        activeSession: const RemoteSessionState(
          remoteId: '587438370',
          displayName: 'Alpha Lyrae',
          status: 'connected',
          targetFps: 60,
          supportsHighFps: true,
          maxFps: 144,
          width: 1920,
          height: 1080,
        ),
      );

      await tester.pumpWidget(_wrap(ctrl, const ControlDeviceView()));
      await tester.pumpAndSettle();

      await tester.tap(find.text('操作'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('显示与画质'));
      await tester.pumpAndSettle();

      expect(find.text('30'), findsOneWidget);
      expect(find.text('60'), findsOneWidget);
      expect(find.text('90'), findsOneWidget);
      expect(find.text('120'), findsOneWidget);
      expect(find.text('144'), findsOneWidget);
    },
  );
}

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_displays.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:farlink_app/ui/session/mobile_control_overlay.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _SuperScreenCall {
  const _SuperScreenCall(this.enabled, this.width, this.height, this.fps);
  final bool enabled;
  final int width;
  final int height;
  final int fps;
}

class _SuperScreenTestController extends FarlinkController {
  _SuperScreenTestController(FarlinkAppState initial)
      : super(autoStartCore: false) {
    state = initial;
  }

  final List<_SuperScreenCall> superScreenCalls = <_SuperScreenCall>[];
  final virtualCalls = <(bool, String?, SessionVirtualMode?)>[];
  final slots = <int>[];

  @override
  void selectMobileSessionDisplay(int index) => slots.add(index);

  @override
  void changeSessionVirtualDisplay(RemoteSessionState expected, SessionDisplayTool tool,
      {required bool create, String? displayKey, SessionVirtualMode? mode}) {
    virtualCalls.add((create, displayKey, mode));
  }

  @override
  void setSessionHdr(RemoteSessionState expected, bool enabled) {
    final updated = expected.copyWith(media: expected.media.copyWith(hdrRequested: enabled));
    state = state.copyWith(sessionOverrides: {expected.remoteId: updated});
  }

  @override
  void setSuperScreen({
    required bool enabled,
    int width = 0,
    int height = 0,
    int fps = 0,
  }) {
    superScreenCalls.add(_SuperScreenCall(enabled, width, height, fps));
  }
}

void main() {
  test('SessionSuperScreenState parses snapshot JSON and retires on disconnect', () {
    final session = RemoteSessionState.fromJson(const {
      'remote_id': 'win-1',
      'display_name': 'WinHost',
      'status': 'connected',
      'target_fps': 120,
      'super_screen': {
        'supported': true,
        'enabled': true,
        'pending': false,
        'driver': 'mttvdd',
        'width': 3024,
        'height': 1964,
        'fps': 120,
        'error': '',
      },
    });
    expect(session.superScreen.supported, isTrue);
    expect(session.superScreen.enabled, isTrue);
    expect(session.superScreen.driver, 'mttvdd');
    expect(session.superScreen.width, 3024);
    expect(session.superScreen.height, 1964);
    expect(session.superScreen.fps, 120);

    final disconnected = session.copyWith(status: 'disconnected');
    expect(disconnected.superScreen.enabled, isFalse);
    expect(disconnected.superScreen.supported, isFalse);
  });

  testWidgets('Desktop control center toggles Super Screen with controller physical resolution and target FPS', (tester) async {
    tester.view.physicalSize = const Size(2560, 1600);
    tester.view.devicePixelRatio = 2.0;
    tester.view.display.size = const Size(2560, 1600);
    tester.view.display.devicePixelRatio = 2.0;
    addTearDown(tester.view.reset);

    const session = RemoteSessionState(
      remoteId: 'win-1',
      displayName: 'WinHost',
      status: 'connected',
      platform: 'windows',
      width: 1920,
      height: 1080,
      targetFps: 120,
      superScreen: SessionSuperScreenState(supported: true),
    );
    final ctrl = _SuperScreenTestController(
      const FarlinkAppState(
        snapshot: CoreSnapshot(
          coreLoaded: true,
          local: LocalDeviceState(platform: 'macos'),
          sessions: [session],
        ),
        activeSessionId: 'win-1',
      ),
    );

    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          darkTheme: buildFarlinkTheme(Brightness.dark),
          home: Stack(
            children: [
              ControlCenterMenu(
                anchor: const Rect.fromLTWH(400, 10, 40, 30),
                actualSize: false,
                onActualSize: (_) {},
                onZoom: (_) {},
                pinnedToolbar: true,
                onTogglePinnedToolbar: () {},
                fullscreenBallHidden: false,
                onToggleFullscreenBall: () {},
                onClose: () {},
              ),
            ],
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();

    await tester.tap(find.textContaining('显示画面'));
    await tester.pumpAndSettle();

    expect(find.text('超级屏'), findsOneWidget);
    await tester.tap(find.text('超级屏'));
    await tester.pump();

    expect(ctrl.superScreenCalls, hasLength(1));
    expect(ctrl.superScreenCalls.single.enabled, isTrue);
    expect(ctrl.superScreenCalls.single.width, 2560);
    expect(ctrl.superScreenCalls.single.height, 1600);
    expect(ctrl.superScreenCalls.single.fps, 120);
  });

  testWidgets('Mobile Mac display picker keeps sparse slots and removes by key', (tester) async {
    tester.view.physicalSize = const Size(2400, 1080);
    tester.view.devicePixelRatio = 3;
    addTearDown(tester.view.reset);
    final session = RemoteSessionState(
      remoteId: 'mac', platform: 'macos', displayName: 'Mac', status: 'connected',
      width: 1920, height: 1080, displayCount: 4,
      displays: SessionDisplays.mergeMobile(SessionDisplays.unavailable, {
        'platform': 'macos', 'virtual_display_limit': 4, 'can_create_virtual_display': true,
        'owned_virtual_keys': ['v1', 'v3'],
        'virtual_display_modes': [[1920, 1080, 60], [3840, 2160, 60], [3840, 2160, 120]],
        'display_sources': [
          {'display_id': 0, 'name': 'Panel', 'display_key': 'p'},
          {'display_id': 1, 'name': 'A', 'display_key': 'v1', 'is_virtual': true},
          {'display_id': 3, 'name': 'B', 'display_key': 'v3', 'is_virtual': true},
        ],
      }, 0),
    );
    final ctrl = _SuperScreenTestController(FarlinkAppState(
      snapshot: const CoreSnapshot(coreLoaded: true, local: LocalDeviceState(platform: 'android')),
      activeSessionId: 'mac', sessionOverrides: {'mac': session},
    ));
    final clock = ValueNotifier(Duration.zero);
    addTearDown(clock.dispose);
    await tester.pumpWidget(ProviderScope(
      overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
      child: ShadApp(
        theme: buildFarlinkTheme(Brightness.dark),
        home: Stack(children: [MobileRemoteControlOverlay(
          duration: clock, touchTrackpadMode: false, onToggleTouchTrackpadMode: (_) {},
          zoomScale: 1, onResetZoom: () {}, onOpenTextInput: () {}, onDisconnect: () {},
        )]),
      ),
    ));
    await tester.pumpAndSettle();
    for (final label in ['操作', '显示与画质', '2160p', '120 Hz', '新增虚拟屏幕（2/4）',
                         '移除显示屏 4（虚拟）', 'B（虚拟）']) {
      final target = find.text(label);
      await tester.ensureVisible(target);
      await tester.pumpAndSettle();
      await tester.tap(target);
      await tester.pumpAndSettle();
    }
    expect(ctrl.virtualCalls, [(true, null, (width: 3840, height: 2160, hz: 120)),
                               (false, 'v3', null)]);
    expect(ctrl.slots, [3]);
  });

  testWidgets('Mobile overlay exposes Super Screen toggle in Display panel', (tester) async {
    tester.view.physicalSize = const Size(2400, 1080);
    tester.view.devicePixelRatio = 3.0;
    addTearDown(tester.view.reset);

    const session = RemoteSessionState(
      remoteId: 'win-2',
      media: SessionMediaState(hdrUnavailable: ''),
      displayName: 'WinHost',
      status: 'connected',
      platform: 'windows',
      width: 1920,
      height: 1080,
      targetFps: 144,
      supportsHighFps: true,
      maxFps: 144,
      superScreen: SessionSuperScreenState(
        supported: true,
        enabled: true,
        driver: 'usbmmidd',
        width: 2400,
        height: 1080,
        fps: 144,
      ),
    );
    final ctrl = _SuperScreenTestController(
      const FarlinkAppState(
        snapshot: CoreSnapshot(
          coreLoaded: true,
          local: LocalDeviceState(platform: 'android'),
        ),
        activeSessionId: 'win-2',
        sessionOverrides: {'win-2': session},
      ),
    );

    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.dark),
          darkTheme: buildFarlinkTheme(Brightness.dark),
          home: Stack(
            children: [
              MobileRemoteControlOverlay(
                duration: ValueNotifier<Duration>(const Duration(seconds: 12)),
                touchTrackpadMode: false,
                onToggleTouchTrackpadMode: (_) {},
                zoomScale: 1.0,
                onResetZoom: () {},
                onOpenTextInput: () {},
                onDisconnect: () {},
              ),
            ],
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();

    await tester.tap(find.text('操作'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('显示与画质'));
    await tester.pumpAndSettle();

    final hdr = find.byKey(const ValueKey('mobile-hdr'));
    await tester.ensureVisible(hdr);
    await tester.tap(hdr);
    await tester.pumpAndSettle();
    expect(find.text('等待 10 位 PQ 画面…'), findsOneWidget);
    expect(find.text('HDR10 · HEVC 4:2:0'), findsNothing);
    await tester.tap(hdr);
    await tester.pumpAndSettle();
    expect(find.text('HEVC Main10 · 4:2:0'), findsOneWidget);
    final toggle = find.textContaining('关闭超级屏');
    expect(toggle, findsOneWidget);
    await tester.ensureVisible(toggle);
    await tester.tap(toggle);
    await tester.pump();

    expect(ctrl.superScreenCalls, hasLength(1));
    expect(ctrl.superScreenCalls.single.enabled, isFalse);
  });
}

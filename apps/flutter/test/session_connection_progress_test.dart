import 'dart:convert';
import 'dart:io';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _ProgressController extends FarlinkController {
  _ProgressController(String platform)
    : super(autoStartCore: false, persistLocalUiPrefs: false) {
    state = FarlinkAppState(
      activeSessionId: 'peer',
      snapshot: CoreSnapshot(local: LocalDeviceState(platform: platform)),
    );
  }

  int cancellations = 0;

  void previews(
    List<DeviceEntry> devices, {
    bool? save = true,
    String? source = 'wallpaper',
    bool coreLoaded = true,
  }) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: coreLoaded,
        local: LocalDeviceState(
          platform: state.snapshot.local.platform,
          saveRemotePreviews: save,
          reportedRemotePreviewSource: source,
        ),
        devices: devices,
        sessions: state.snapshot.sessions,
      ),
    );
  }

  void emit(
    String phase, {
    String status = 'connecting',
    String mode = 'auto',
    String lanId = '',
    String traversal = 'unknown',
    String detail = '',
    String name = '书房的 MacBook Pro',
    bool texture = true,
    bool frame = false,
  }) {
    final session = RemoteSessionState(
      remoteId: 'peer',
      displayName: name,
      status: status,
      connectionPhase: phase,
      connectionMode: mode,
      lanDeviceId: lanId,
      lanAddress: mode == 'direct' ? '192.0.2.1' : '',
      connectionDetail: detail,
      traversal: traversal,
      width: frame ? 1920 : 0,
      height: frame ? 1080 : 0,
    );
    final snapshot = state.snapshot;
    state = state.copyWith(
      activeTextureId: texture ? 8 : null,
      clearTextureId: !texture,
      snapshot: state.mobileViewer
          ? snapshot
          : CoreSnapshot(
              coreLoaded: snapshot.coreLoaded,
              local: snapshot.local,
              devices: snapshot.devices,
              sessions: [session],
            ),
      sessionOverrides: state.mobileViewer ? {'peer': session} : const {},
    );
  }

  @override
  Future<void> disconnectActiveSession({
    bool keepVirtualDisplay = false,
  }) async {
    cancellations++;
  }
}

Future<_ProgressController> _mount(
  WidgetTester tester, {
  String platform = 'android',
  String phase = 'signaling',
  Size size = const Size(800, 450),
  bool reduceMotion = false,
  bool dark = false,
  double scale = 1,
  Stopwatch Function()? stopwatch,
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
  final ctrl = _ProgressController(platform)..emit(phase);
  await tester.pumpWidget(
    ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith((_) => ctrl),
        connectionStopwatchProvider.overrideWithValue(
          stopwatch ?? tester.binding.clock.stopwatch,
        ),
      ],
      child: ShadApp(
        theme: buildFarlinkTheme(dark ? Brightness.dark : Brightness.light),
        home: Builder(
          builder: (context) => MediaQuery(
            data: MediaQuery.of(context).copyWith(
              disableAnimations: reduceMotion,
              textScaler: TextScaler.linear(scale),
            ),
            child: const ControlDeviceView(),
          ),
        ),
      ),
    ),
  );
  await tester.pump();
  return ctrl;
}

final _focus = find.byKey(const ValueKey('connection-focus'));
final _ring = find.descendant(
  of: _focus,
  matching: find.byType(RotationTransition),
);

void _expectFocus(WidgetTester tester, String text) {
  expect(
    tester.getCenter(find.text(text)).dy,
    closeTo(tester.getCenter(_focus).dy, .1),
  );
  expect(find.bySemanticsLabel('正在$text'), findsOneWidget);
}

// A generated 4 × 3 JPEG, unrelated to any real device.
final _jpeg = base64Decode(
  '/9j/4AAQSkZJRgABAQAASABIAAD/4QBARXhpZgAATU0AKgAAAAgAAYdpAAQAAAABAAAAGgAAAAAA'
  'AqACAAQAAAABAAAABKADAAQAAAABAAAAAwAAAAD/7QA4UGhvdG9zaG9wIDMuMAA4QklNBAQAAAAA'
  'AAA4QklNBCUAAAAAABDUHYzZjwCyBOmACZjs+EJ+/8AAEQgAAwAEAwEiAAIRAQMRAf/EAB8AAAEF'
  'AQEBAQEBAAAAAAAAAAABAgMEBQYHCAkKC//EALUQAAIBAwMCBAMFBQQEAAABfQECAwAEEQUSITFB'
  'BhNRYQcicRQygZGhCCNCscEVUtHwJDNicoIJChYXGBkaJSYnKCkqNDU2Nzg5OkNERUZHSElKU1RV'
  'VldYWVpjZGVmZ2hpanN0dXZ3eHl6g4SFhoeIiYqSk5SVlpeYmZqio6Slpqeoqaqys7S1tre4ubrC'
  'w8TFxsfIycrS09TV1tfY2drh4uPk5ebn6Onq8fLz9PX29/j5+v/EAB8BAAMBAQEBAQEBAQEAAAAA'
  'AAABAgMEBQYHCAkKC//EALURAAIBAgQEAwQHBQQEAAECdwABAgMRBAUhMQYSQVEHYXETIjKBCBRC'
  'kaGxwQkjM1LwFWJy0QoWJDThJfEXGBkaJicoKSo1Njc4OTpDREVGR0hJSlNUVVZXWFlaY2RlZmdo'
  'aWpzdHV2d3h5eoKDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT'
  '1NXW19jZ2uLj5OXm5+jp6vLz9PX29/j5+v/bAEMAAQEBAQEBAgEBAgMCAgIDBAMDAwMEBQQEBAQE'
  'BQYFBQUFBQUGBgYGBgYGBgcHBwcHBwgICAgICQkJCQkJCQkJCf/bAEMBAQEBAgICBAICBAkGBQYJ'
  'CQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCf/dAAQAAf/a'
  'AAwDAQACEQMRAD8A/m0+NP7Qnxi8ZfFLW9b1/W5JLlrp0LRRQwKQhwPkhRFzjvjJ7mvLv+FtfEj/'
  'AKDFx+Y/wrK+IP8AyPutf9fkv/oVchX9UfWKkfdjJpLzPwunhqc4qc4pt+R//9k=',
);

final _veil = find.byKey(const ValueKey('connection-wallpaper-overlay'));

Future<void> _waitForWallpaper(WidgetTester tester) async {
  for (var i = 0; i < 100 && _veil.evaluate().isEmpty; i++) {
    await tester.runAsync(
      () => Future<void>.delayed(const Duration(milliseconds: 10)),
    );
    await tester.pump();
  }
  expect(_veil, findsOneWidget);
}

Directory _cache() {
  final dir = Directory.systemTemp.createTempSync('progress-cache-');
  addTearDown(() => dir.deleteSync(recursive: true));
  return dir;
}

class _ElapsedClock extends Stopwatch {
  int milliseconds = 0;
  @override
  int get elapsedMilliseconds => milliseconds;
}

void main() {
  testWidgets(
    '100 ms refresh samples monotonic time without rebuilding the session',
    (tester) async {
      final clock = _ElapsedClock();
      final ctrl = await _mount(tester, stopwatch: () => clock);
      String elapsed() => tester
          .widget<Text>(find.byKey(const ValueKey('connection-elapsed')))
          .data!;
      expect(elapsed(), contains('0.0 s'));
      final previous = debugOnRebuildDirtyWidget;
      var sessionBuilds = 0;
      debugOnRebuildDirtyWidget = (element, builtOnce) {
        previous?.call(element, builtOnce);
        if (element.widget is ControlDeviceView) sessionBuilds++;
      };
      addTearDown(() => debugOnRebuildDirtyWidget = previous);
      clock.milliseconds = 101;
      await tester.pump(const Duration(milliseconds: 99));
      expect(elapsed(), contains('0.0 s'));
      await tester.pump(const Duration(milliseconds: 1));
      expect(elapsed(), contains('0.1 s'));
      clock.milliseconds = 201;
      await tester.pump(const Duration(milliseconds: 100));
      expect(elapsed(), contains('0.2 s'));
      clock.milliseconds = 3781;
      await tester.pump(const Duration(milliseconds: 100));
      expect(elapsed(), contains('3.7 s'));
      expect(sessionBuilds, 0);
      ctrl.emit('authenticating');
      await tester.pump();
      expect(elapsed(), contains('3.7 s'));
      ctrl.emit('failed', status: 'failed');
      await tester.pump();
      expect(clock.isRunning, isFalse);
    },
  );

  for (final platform in ['android', 'macos', 'windows', 'linux']) {
    testWidgets('$platform omits only the in-progress cancel action', (
      tester,
    ) async {
      final ctrl = await _mount(tester, platform: platform);
      expect(find.text('取消连接'), findsNothing);
      expect(find.byKey(const ValueKey('connection-elapsed')), findsOneWidget);
      _expectFocus(tester, '连接信令通道');
      ctrl.emit('failed', status: 'failed');
      await tester.pump();
      expect(find.text('重新连接'), findsOneWidget);
      await tester.tap(find.text('返回列表'));
      await tester.pump();
      expect(ctrl.cancellations, 1);
    });
  }

  testWidgets(
    'desktop requires a matching raw record, verified source and saving enabled',
    (tester) async {
      final dir = _cache();
      final jpg = File('${dir.path}/peer.jpg')..writeAsBytesSync(_jpeg);
      final png = File('${dir.path}/peer.png')..writeAsBytesSync(_jpeg);
      final ctrl = await _mount(tester, platform: 'macos');
      DeviceEntry entry(String id, String path, {String version = '1'}) =>
          DeviceEntry(
            id: id,
            displayName: 'same host',
            thumbnailPath: path,
            thumbnailVersion: version,
            platform: 'macos',
          );
      final peer = entry('peer', jpg.path);
      ctrl.previews([peer]);
      await _waitForWallpaper(tester);
      final veil = tester.widget<ColoredBox>(_veil).color;
      expect(veil.r, 1);
      expect(veil.g, 1);
      expect(veil.b, 1);
      expect(veil.a, greaterThan(.5));
      ctrl.previews([peer], save: false);
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.previews([peer], source: 'screenshot');
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.previews([peer], source: null);
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.previews([peer], save: null);
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.previews([peer], coreLoaded: false);
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.previews([entry('peer', png.path), entry('other', jpg.path)]);
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.previews([peer]);
      await _waitForWallpaper(tester);
      jpg.deleteSync();
      ctrl.previews([entry('peer', jpg.path, version: '2')]);
      await tester.pump();
      expect(_veil, findsNothing);
      expect(tester.takeException(), isNull);
    },
  );

  testWidgets(
    'a mobile JPEG is not evidence of a wallpaper and LAN requires a stable ID',
    (tester) async {
      final file = File(
        '${_cache().path}/2d2adb61-d51f-4025-9888-0b716e0dadc2.jpg',
      )..writeAsBytesSync(_jpeg);
      final ctrl = await _mount(tester, platform: 'ios');
      final lan = DeviceEntry(
        id: 'lan:stable',
        lan: true,
        lanDeviceId: 'stable',
        lanAddress: '192.0.2.1',
        displayName: 'Office',
        thumbnailPath: file.path,
      );
      ctrl.emit('lan_connecting', mode: 'direct', lanId: 'stable');
      ctrl.previews([lan]);
      await _waitForWallpaper(tester);
      ctrl.previews([lan], source: 'screenshot');
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.emit('lan_connecting', mode: 'direct', lanId: 'different');
      ctrl.previews([lan]);
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.emit('lan_connecting', mode: 'direct');
      await tester.pump();
      expect(_veil, findsNothing);
      ctrl.emit('lan_connecting', mode: 'direct', lanId: 'stable');
      await _waitForWallpaper(tester);
    },
  );

  testWidgets(
    'a phase change staggers adjacent lines and keeps the ring turning',
    (tester) async {
      final ctrl = await _mount(tester);
      double y(String label) => tester.getCenter(find.text(label)).dy;
      double angle() => tester.widget<RotationTransition>(_ring).turns.value;
      _expectFocus(tester, '连接信令通道');
      final center = y('连接信令通道');
      final next = y('验证设备身份');
      final after = y('等待对方响应');
      final start = angle();
      expect(next, greaterThan(center));
      expect(after, greaterThan(next));
      await tester.pump(const Duration(milliseconds: 210));
      expect(angle(), greaterThan(start + .15));

      ctrl.emit('authenticating');
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 180));
      final progress = (next - y('验证设备身份')) / (next - center);
      final following = (after - y('等待对方响应')) / (after - next);
      expect(progress, inExclusiveRange(0, 1));
      expect(following, inExclusiveRange(0, progress));
      expect(y('连接信令通道'), lessThan(center));
      await tester.pump(const Duration(milliseconds: 300));
      _expectFocus(tester, '验证设备身份');
      await tester.pump(const Duration(seconds: 12));
      _expectFocus(tester, '验证设备身份');
    },
  );

  testWidgets('rapid updates retarget in flight and a rollback can move back', (
    tester,
  ) async {
    final ctrl = await _mount(tester, phase: 'waiting_network');
    _expectFocus(tester, '等待网络恢复');
    expect(find.text('网络受限'), findsOneWidget);
    ctrl.emit('signaling_identity');
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 180));
    final here = tester.getCenter(find.text('确认本机在线'));
    ctrl.emit('signaling');
    await tester.pump();
    expect(tester.getCenter(find.text('确认本机在线')), here);
    await tester.pump(const Duration(milliseconds: 460));
    _expectFocus(tester, '连接信令通道');
    ctrl.emit('waiting_network');
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 460));
    _expectFocus(tester, '等待网络恢复');
  });

  testWidgets('P2P retries and relay follow actual callbacks without motion', (
    tester,
  ) async {
    final ctrl = await _mount(tester, phase: 'signaling', reduceMotion: true);
    _expectFocus(tester, '连接信令通道');
    final turns = tester.widget<RotationTransition>(_ring).turns;
    final start = turns.value;
    for (final (phase, label) in [
      ('authenticating', '验证设备身份'),
      ('requesting', '等待对方响应'),
      ('gathering', '收集网络地址'),
      ('ice_checking', '协商连接路径'),
      ('p2p_retrying', '重试 P2P 直连'),
      ('turn_connecting', '建立中转通道'),
      ('waiting_frame', '接收视频首帧'),
    ]) {
      ctrl.emit(phase);
      await tester.pump();
      _expectFocus(tester, label);
    }
    await tester.pump(const Duration(milliseconds: 370));
    expect(turns.value, start);
    ctrl.emit('connected', status: 'connected', texture: false, frame: true);
    await tester.pump();
    _expectFocus(tester, '准备显示画面');
    expect(find.text('操作'), findsOneWidget);
    expect(find.byKey(const ValueKey('session-network-hud')), findsOneWidget);
    ctrl.emit('connected', status: 'connected', frame: true);
    await tester.pump();
    expect(_focus, findsNothing);
    expect(find.byType(Texture), findsOneWidget);
    expect(find.text('操作'), findsOneWidget);
    expect(find.byKey(const ValueKey('session-network-hud')), findsOneWidget);
  });

  testWidgets(
    'iOS keeps cancellation visible and actionable at large text sizes',
    (tester) async {
      final ctrl = await _mount(
        tester,
        platform: 'ios',
        size: const Size(320, 218),
        dark: true,
        scale: 2,
      );
      ctrl.emit('signaling', name: '书房的电脑' * 16, detail: '很长的连接说明' * 16);
      await tester.pump();
      _expectFocus(tester, '连接信令通道');
      final cancel = find.text('取消连接');
      expect(find.byKey(const ValueKey('session-network-hud')), findsNothing);
      expect(find.text('操作'), findsNothing);
      expect(tester.getCenter(_focus).dx, closeTo(160, .1));
      expect(
        tester.getRect(_focus).bottom,
        lessThan(tester.getRect(cancel).top),
      );
      expect(tester.takeException(), isNull);
      await tester.tap(cancel);
      await tester.pump();
      expect(ctrl.cancellations, 1);
    },
  );

  testWidgets('short iOS windows keep cancel and the current line visible', (
    tester,
  ) async {
    final ctrl = await _mount(
      tester,
      platform: 'ios',
      size: const Size(320, 240),
    );
    ctrl.emit('signaling', name: '远端设备' * 16, detail: '网络路径' * 24);
    for (final size in [
      const Size(320, 240),
      const Size(480, 152),
      const Size(190, 110),
      const Size(250, 580),
    ]) {
      tester.view.physicalSize = size;
      await tester.pump();
      _expectFocus(tester, '连接信令通道');
      expect(tester.takeException(), isNull, reason: 'viewport $size');
      final cancel = find.text('取消连接');
      expect(tester.getBottomRight(cancel).dy, lessThan(size.height));
      expect(
        tester.getRect(_focus).bottom,
        lessThan(tester.getRect(cancel).top),
      );
      expect(cancel.hitTestable(), findsOneWidget);
      if (size.height >= 152) {
        expect(
          find.byKey(const ValueKey('connection-elapsed')),
          findsOneWidget,
        );
      }
    }
  });

  testWidgets(
    'desktop LAN progresses from auth through media setup and answer',
    (tester) async {
      final ctrl = await _mount(
        tester,
        platform: 'macos',
        phase: 'lan_connecting',
        reduceMotion: true,
      );
      _expectFocus(tester, '建立局域网直连');
      expect(find.text('连接信令通道'), findsNothing);
      for (final (phase, label) in [
        ('authenticating', '验证设备身份'),
        ('preparing_media', '准备媒体通道'),
        ('requesting', '等待对方响应'),
        ('ice_checking', '协商连接路径'),
        ('waiting_frame', '接收视频首帧'),
      ]) {
        ctrl.emit(phase, mode: 'direct', texture: false);
        await tester.pump();
        _expectFocus(tester, label);
        expect(find.text('收集网络地址'), findsNothing);
        expect(find.text('建立中转通道'), findsNothing);
      }
    },
  );

  for (final platform in ['ios', 'android']) {
    testWidgets('$platform direct connections only preview observable phases', (
      tester,
    ) async {
      await _mount(tester, platform: platform, phase: 'lan_connecting');
      _expectFocus(tester, '建立局域网直连');
      expect(find.text('验证设备身份'), findsNothing);
      expect(find.text('收集网络地址'), findsNothing);
      expect(find.text('接收视频首帧'), findsOneWidget);
    });
  }

  testWidgets(
    'iOS controller can start with a ready identity or wait for login',
    (tester) async {
      final ctrl = await _mount(tester, platform: 'ios', reduceMotion: true);
      _expectFocus(tester, '连接信令通道');
      expect(find.text('确认本机在线'), findsNothing);
      expect(find.text('等待对方响应'), findsOneWidget);
      for (final (phase, label) in [
        ('signaling_identity', '确认本机在线'),
        ('signaling', '连接信令通道'),
        ('requesting', '等待对方响应'),
        ('gathering', '收集网络地址'),
        ('turn_connecting', '建立中转通道'),
      ]) {
        ctrl.emit(phase);
        await tester.pump();
        _expectFocus(tester, label);
        expect(find.text('验证设备身份'), findsNothing);
      }
    },
  );

  testWidgets('desktop handles a reused login and a new strict P2P attempt', (
    tester,
  ) async {
    final ctrl = await _mount(
      tester,
      platform: 'macos',
      phase: 'requesting',
      reduceMotion: true,
    );
    _expectFocus(tester, '等待对方响应');
    expect(find.text('验证设备身份'), findsNothing);
    for (final (phase, label) in [
      ('ice_checking', '协商连接路径'),
      ('p2p_retrying', '重试 P2P 直连'),
      ('signaling', '连接信令通道'),
      ('authenticating', '验证设备身份'),
      ('requesting', '等待对方响应'),
    ]) {
      ctrl.emit(phase, mode: 'p2p');
      await tester.pump();
      _expectFocus(tester, label);
      expect(find.text('建立中转通道'), findsNothing);
    }
  });

  testWidgets(
    'desktop previews the request but never completes skipped steps',
    (tester) async {
      final ctrl = await _mount(tester, platform: 'macos', phase: 'signaling');
      expect(find.text('确认本机在线'), findsNothing);
      expect(find.text('等待对方响应'), findsOneWidget);
      ctrl.emit('gathering', mode: 'relay', detail: 'TURN / UDP');
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 480));
      _expectFocus(tester, '收集网络地址');
      expect(find.text('验证设备身份'), findsNothing);
      expect(find.text('建立中转通道'), findsOneWidget);
      expect(find.text('TURN / UDP'), findsOneWidget);
      expect(find.byKey(const ValueKey('session-network-hud')), findsNothing);
    },
  );

  testWidgets(
    'unknown phases do not invent progress and failure replaces the overlay',
    (tester) async {
      final ctrl = await _mount(tester, platform: 'macos', phase: '');
      ctrl.emit('new_phase', traversal: 'relay', detail: 'TURN / TCP');
      await tester.pump();
      _expectFocus(tester, '准备远程连接');
      expect(find.text('TURN / TCP'), findsOneWidget);
      ctrl.emit('failed', status: 'failed');
      await tester.pump();
      expect(_focus, findsNothing);
      expect(find.text('重新连接'), findsOneWidget);
      expect(find.text('返回列表'), findsOneWidget);
    },
  );
}

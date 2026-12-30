import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_displays.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:farlink_app/ui/widgets/home_icon.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show ShadApp;

const _channel = MethodChannel('cn.farlink.app/control-menu');
typedef _Row = Map<Object?, Object?>;

class _Controller extends FarlinkController {
  _Controller() : super(autoStartCore: false) {
    connect();
  }
  final volumes = <int>[];
  final fps = <int>[];
  final power = <(String, String, int?)>[];

  @override
  Future<bool> sendPowerAction({
    required String remoteId,
    required String op,
    int? displayBinding,
  }) async {
    power.add((remoteId, op, displayBinding));
    return true;
  }

  void connect({int binding = 1, bool locked = false}) {
    state = FarlinkAppState(
      activeSessionId: 'preview',
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'macos'),
        sessions: [
          RemoteSessionState(
            remoteId: 'preview',
            displayName: 'PC',
            status: 'connected',
            platform: 'windows',
            viewOnlyLocked: locked,
            targetFps: 120,
            displays: SessionDisplays.parse({
              'display_binding': binding,
              'display_revision': 1,
              'received_display': 0,
              'display_sources': [
                {
                  'display_id': 0,
                  'name': 'Studio',
                  'display_key': 'panel',
                  'mode_key': 'panel',
                  'scale_percent': 100,
                },
              ],
            }),
          ),
        ],
      ),
    );
  }

  @override
  void setVolumePercent(int percent) => volumes.add(percent);

  @override
  void setSessionQuality({
    int? qualityPreset,
    int? targetFps,
    int? bitrateCapBps,
    bool? customBitrate,
  }) {
    if (targetFps != null) fps.add(targetFps);
  }
}

class _Popup {
  final controller = _Controller();
  final messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  final answer = Completer<_Row>();
  final updates = <_Row>[];
  final writes = <_Row>[];
  int reads = 0;
  int closed = 0;
  int cancelled = 0;
  bool pending = false;
  late _Row args;

  _Row item(String label, [_Row? parent]) {
    final list = parent == null ? args['items'] : parent['children'];
    return (list as List).cast<_Row>().singleWhere(
      (row) => row['label'] == label,
    );
  }

  Future<void> mount(WidgetTester tester, {bool unavailable = false}) async {
    messenger.setMockMethodCallHandler(_channel, (call) async {
      switch (call.method) {
        case 'available':
          return true;
        case 'show':
          if (unavailable) throw PlatformException(code: 'missing_view');
          args = call.arguments as _Row;
          return answer.future;
        case 'update':
          updates.add(call.arguments as _Row);
        case 'cancel':
          cancelled++;
        default:
          fail('Unexpected menu call ${call.method}');
      }
      return null;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
    await tester.pumpWidget(
      ProviderScope(
        overrides: [
          farlinkControllerProvider.overrideWith((_) => controller),
          sessionDisplayToolProvider.overrideWithValue((id, request) {
            if (request['op'] != 'display_modes') {
              writes.add(request);
              return {'ok': true};
            }
            reads++;
            return {
              ...request,
              'ok': true,
              'pending': pending,
              'current': [1920, 1080],
              'modes': [
                [1920, 1080],
                [2560, 1440],
              ],
              'refresh_hz': 60,
              'refresh_rates': [60, 120],
              'scale_percent': 100,
              'scales': [100, 150],
            };
          }),
        ],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: ControlCenterMenu(
            anchor: const Rect.fromLTWH(600, 4, 72, 28),
            onClose: () => closed++,
            onZoom: (_) {},
            actualSize: false,
            onActualSize: (_) {},
            pinnedToolbar: false,
            onTogglePinnedToolbar: () {},
            fullscreenBallHidden: false,
            onToggleFullscreenBall: () {},
          ),
        ),
      ),
    );
    // Let the probe finish without advancing past the 220 ms poll interval.
    await tester.pump();
    await tester.pump();
    await tester.pump();
  }

  Future<void> volume(int value, {int? token}) async {
    await messenger.handlePlatformMessage(
      _channel.name,
      _channel.codec.encodeMethodCall(
        MethodCall('slider', {
          'id': 'audio',
          'value': value,
          'token': token ?? args['token'],
        }),
      ),
      (_) {},
    );
  }

  Future<void> finish(
    WidgetTester tester, {
    Object? selected,
    int? volume,
  }) async {
    answer.complete({
      'token': args['token'],
      'selected': selected,
      if (volume != null) 'values': {'audio': volume},
    });
    await tester.pump();
    await tester.pumpWidget(const SizedBox());
  }
}

void main() {
  final mac = TargetPlatformVariant.only(TargetPlatform.macOS);

  testWidgets(
    'Mac sends a view-anchored three-level menu and dispatches a leaf once',
    (tester) async {
      final popup = _Popup();
      await popup.mount(tester);
      expect(popup.args['viewId'], tester.view.viewId);
      expect(popup.args['x'], 672);
      expect(popup.args['bottom'], 32);
      expect(popup.args.containsKey('opacity'), isFalse);
      final window = popup.item('窗口');
      final labels = (window['children'] as List).cast<_Row>().map(
        (r) => r['label'],
      );
      expect(labels, isNot(contains('菜单不透明度')));
      final smallWindow = popup.item('小窗不透明度', window);
      expect(popup.item('小窗不透明度', smallWindow)['type'], 'slider');
      expect(popup.item('切换下一个屏幕')['enabled'], false);
      expect(popup.item('退出远控')['destructive'], true);
      final quality = popup.item('画质');
      expect(quality['icon'], HomeGlyph.preview.assetPath);
      expect(popup.item('120 帧', quality)['checked'], true);
      final custom = popup.item('自定义帧率', quality);
      expect(popup.item('自定义帧率', custom)['type'], 'slider');
      expect(popup.item('自定义帧率', custom)['commitOnRelease'], isTrue);
      final bitrate = popup.item('自定义码率', quality);
      expect(popup.item('码率', bitrate)['commitOnRelease'], isTrue);
      expect(popup.item('小窗不透明度', smallWindow)['commitOnRelease'], isNull);
      expect(find.text('画质'), findsNothing);
      await popup.finish(tester, selected: popup.item('165', custom)['id']);
      expect(popup.controller.fps, [165]);
      expect(popup.closed, 1);
    },
    variant: mac,
  );

  testWidgets(
    'Mac menu only applies changes from this popup, once, within range',
    (tester) async {
      final popup = _Popup();
      await popup.mount(tester);
      await popup.volume(33, token: -1);
      await popup.volume(-1);
      await popup.volume(38);
      await popup.volume(38);
      await popup.finish(tester, volume: 38);
      expect(popup.controller.volumes, [0, 38]);
      expect(popup.closed, 1);
    },
    variant: mac,
  );

  testWidgets(
    'Pending modes update the native leaves and keep the target binding',
    (tester) async {
      final popup = _Popup()..pending = true;
      await popup.mount(tester);
      final display = (popup.args['items'] as List).first as _Row;
      final refresh = popup.item('显示器刷新率', display);
      expect(refresh['symbol'], isNotEmpty);
      expect(popup.item('120Hz', refresh)['enabled'], false);
      expect(popup.reads, 1);
      popup.pending = false;
      await tester.pump(const Duration(milliseconds: 240));
      expect(popup.updates.last.containsKey('opacity'), isFalse);
      final modes = popup.updates.last['modes'] as _Row;
      final rows = (modes['displayRefreshRate'] as List).cast<_Row>();
      final hz = rows.singleWhere((row) => row['label'] == '120Hz');
      expect(hz['enabled'], true);
      await popup.finish(tester, selected: hz['id']);
      expect(popup.writes.single['op'], 'set_display_refresh');
      expect(popup.writes.single['refresh_hz'], 120);
      expect(popup.writes.single['display_binding'], 1);
      expect(popup.writes.single['display_key'], 'panel');
    },
    variant: mac,
  );

  testWidgets(
    'Replacing a session invalidates its menu and pending slider value',
    (tester) async {
      final popup = _Popup();
      await popup.mount(tester);
      final quality = popup.item('画质');
      popup.controller.connect(binding: 2);
      await popup.volume(10);
      await tester.pump();
      await popup.finish(
        tester,
        selected: popup.item('90 帧', quality)['id'],
        volume: 40,
      );
      expect(popup.controller.fps, isEmpty);
      expect(popup.controller.volumes, isEmpty);
      expect(popup.cancelled, 1);
      expect(popup.closed, 1);
    },
    variant: mac,
  );

  for (final changed in [false, true]) {
    testWidgets(
      'Control center confirms on the session view (binding changed: $changed)',
      (tester) async {
        final popup = _Popup();
        const native = MethodChannel('cn.farlink.app/native');
        final reply = Completer<Map>();
        final requests = <Map>[];
        popup.messenger.setMockMethodCallHandler(native, (call) async {
          if (call.method != 'showDeviceConfirmation') return null;
          requests.add(call.arguments as Map);
          return reply.future;
        });
        addTearDown(
          () => popup.messenger.setMockMethodCallHandler(native, null),
        );
        await popup.mount(tester);
        final shutdown = popup.item('关闭被控端', popup.item('安全'));
        popup.answer.complete({
          'token': popup.args['token'],
          'selected': shutdown['id'],
        });
        await tester.pump();
        expect(requests.single['viewId'], popup.args['viewId']);
        expect(requests.single['title'], '被控端关机');
        expect(popup.controller.power, isEmpty);
        if (changed) popup.controller.connect(binding: 2);
        reply.complete({'confirmed': true});
        await tester.pump();
        expect(popup.controller.power, [
          if (!changed) ('preview', 'shutdown_remote_bound', 1),
        ]);
        await tester.pumpWidget(const SizedBox());
      },
      variant: mac,
    );
  }

  testWidgets(
    'View-only sessions never offer display changes or remote power',
    (tester) async {
      final popup = _Popup();
      popup.controller.connect(locked: true);
      await popup.mount(tester);
      expect(popup.item('观看模式')['enabled'], false);
      final security = popup.item('安全')['children'] as List;
      expect(
        security.cast<_Row>().map((e) => e['label']),
        isNot(contains('关闭被控端')),
      );
      expect(popup.reads, 0);
      await popup.finish(tester);
      expect(popup.closed, 1);
    },
    variant: mac,
  );

  testWidgets('A detached Mac view falls back to the in-window menu', (
    tester,
  ) async {
    final popup = _Popup();
    await popup.mount(tester, unavailable: true);
    expect(find.text('画质'), findsOneWidget);
    expect(popup.closed, 0);
    await tester.pumpWidget(const SizedBox());
  }, variant: mac);
}

import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/route_preferences.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/services.dart' show MethodChannel;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _id = 'format-test-peer';

class _FormatController extends FarlinkController {
  _FormatController({SessionMediaState media = const SessionMediaState(binding: 17,
      hdrUnavailable: 'hdr_output_unavailable', turnUnavailable: 'signaling_unavailable')})
      : super(autoStartCore: false, persistLocalUiPrefs: false) {
    publish(media);
  }

  void publish(SessionMediaState media, {String route = 'direct', bool resolution = true}) {
    state = FarlinkAppState(
      activeSessionId: _id,
      snapshot: CoreSnapshot(
        coreLoaded: true,
        local: const LocalDeviceState(platform: 'macos'),
        sessions: [
          RemoteSessionState(
            remoteId: _id,
            displayName: 'Test host',
            status: 'connected',
            traversal: route,
            supportsResolutionCap: resolution,
            bitrateCapBps: 60000000,
            targetFps: 120,
            media: media,
          ),
        ],
      ),
    );
  }

  void refreshRoute() => syncRouteQuality(state.activeSession);
  @override
  int sendSessionQualityRequest({required String remoteId, required int qualityPreset,
      required int targetFps, required int bitrateCapBps}) => 0;


  bool rejectSwitch = false;
  final requests = <Map<String, dynamic>>[];
  final permission = Completer<bool>();
  FarlinkAppState get current => state;

  @override
  Future<bool> requestSessionMicrophonePermission() => permission.future;

  @override
  Map<String, dynamic> sendSessionMediaRequest(String id, Map<String, dynamic> request) {
    requests.add(request);
    if (rejectSwitch) return {'ok': false, 'error': 'signaling_unavailable'};
    return {'ok': true, 'reconnecting': request['op'] != 'set_microphone', 'remote_id': id};
  }
}

void main() {
  test('the control center describes the negotiated microphone destination and gamepad', () {
    final m = SessionMediaState.fromCore({
      'binding': 2, 'virtual_microphone': true, 'gamepad': 'available',
    }).copyWith(decodedBits: 10);
    expect(m.canToggleMicrophone, isTrue);
    expect(m.microphoneDetail, contains('CABLE Output'));
    expect(m.gamepad, 'available');
    final unavailable = SessionMediaState.fromCore({
      'binding': 3, 'microphone_unavailable': 'host_virtual_microphone_missing',
    });
    expect(unavailable.canToggleMicrophone, isFalse);
    expect(unavailable.microphoneDetail, contains('VB-CABLE'));
  });

  test('a muted virtual cable identifies the right Windows control and permits retry', () {
    for (final (reason, endpoint) in [
      ('host_cable_input_silent', 'CABLE Input'),
      ('host_cable_output_silent', 'CABLE Output'),
      ('host_cable_app_silent', '音量合成器'),
    ]) {
      final media = SessionMediaState.fromCore({
        'binding': 4, 'virtual_microphone': true, 'microphone_error': reason,
      });
      expect(media.microphoneDetail, contains(endpoint));
      expect(media.microphoneDetail, contains('静音'));
      expect(media.microphoneRequested, isFalse);
      expect(media.canToggleMicrophone, isTrue);
    }
  });

  test('grant after explicit suspension cannot start microphone uplink', () async {
    final ctrl = _FormatController();
    addTearDown(ctrl.dispose);
    final enable = ctrl.toggleSessionMicrophone(_id, 17);
    ctrl.suspendSessionMicrophone();
    ctrl.permission.complete(true);
    await enable;
    expect(ctrl.requests, isEmpty);
    expect(ctrl.current.activeSession?.media.microphoneActive, isFalse);
  });

  test('a newly connected session with the same ID cannot inherit microphone consent', () async {
    final ctrl = _FormatController();
    addTearDown(ctrl.dispose);
    final enable = ctrl.toggleSessionMicrophone(_id, 17);
    ctrl.publish(const SessionMediaState(binding: 18));
    ctrl.permission.complete(true);
    await enable;
    expect(ctrl.requests, isEmpty);
    expect(ctrl.current.activeSession?.media.microphoneRequested, isFalse);
  });

  test('TURN transport selection and release use the live session binding', () {
    final ctrl = _FormatController(media: const SessionMediaState(binding: 17, turnTransports: 2));
    addTearDown(ctrl.dispose);
    final original = ctrl.current.activeSession!;
    ctrl.useSessionTurnOnce(original, 'tcp');
    expect(ctrl.current.activeSession?.media.turnState, isNull);
    ctrl.publish(const SessionMediaState(binding: 18, turnState: 'relay', turnTransport: 'tcp'));
    ctrl.useSessionTurnOnce(original, 'default');
    expect(ctrl.requests, hasLength(1));
    ctrl.useSessionTurnOnce(ctrl.current.activeSession!, 'default');
    expect(ctrl.requests, [
      {'op': 'turn_once', 'transport': 'tcp', 'media_binding': 17},
      {'op': 'turn_once', 'transport': 'default', 'media_binding': 18},
    ]);
  });

  test('a request alone proves neither the relay route nor the output format', () {
    final media = RemoteSessionState.fromJson({
      'remote_id': _id, 'status': 'connecting', 'true_color': true,
      'media': {'true_color_requested': true, 'turn_state': 'connecting', 'turn_transport': 'tcp'},
    }).media;
    expect(media.videoFormatLabel, '未确认');
    expect(media.turnDetail, '正在建立 TURN/TCP');
    expect(sessionRouteLabel(traversal: 'relay', lan: false, encrypted: false), '中转连接');
    final output = SessionMediaState.fromCore({
      'chroma': '444', 'decoded_bits': 10, 'texture': 'bgra8',
    });
    expect(output.videoFormatLabel, '真彩 4:4:4 · 解码 10 位 · BGRA 8 位');
  });

  test('HDR is not reported for a request or a ten-bit SDR decode', () {
    final waiting = SessionMediaState.fromCore({
      'chroma': '444', 'decoded_bits': 10, 'texture': 'bgra8', 'hdr_requested': true,
    });
    expect(waiting.videoFormatLabel, isNot(contains('HDR')));
    final pq = SessionMediaState.fromCore({
      'chroma': '444', 'decoded_bits': 10, 'texture': 'hdr10',
      'hdr_requested': true, 'hdr_input': true, 'hdr_active': true,
    });
    expect(pq.videoFormatLabel, startsWith('HDR 4:4:4'));
  });
  test('a DXGI texture does not turn a 4:2:0 frame into true color', () {
    final fallback = SessionMediaState.fromCore({
      'binding': 17, 'true_color_requested': true, 'chroma': '420',
      'true_color_result': 'host_sent_420', 'texture': 'dxgi_bgra8', 'decoded_bits': 8,
    });
    expect(fallback.videoFormatLabel, '常规色彩 4:2:0 · 解码 8 位 · BGRA 8 位 · DXGI');
    expect(fallback.trueColorDetail, contains('回落'));
    expect(fallback.canSelectTrueColor, isTrue);
    expect(fallback.canSelectStandardColor, isTrue);
    const waiting = SessionMediaState(binding: 17, trueColorRequested: true);
    expect(waiting.canSelectTrueColor, isFalse);
    expect(waiting.trueColorDetail, contains('等待'));
    const blocked = SessionMediaState(
      binding: 17, trueColorRequested: true, trueColorUnavailable: 'host_true_color_unavailable',
    );
    expect(blocked.canSelectTrueColor, isFalse);
    expect(blocked.trueColorDetail, contains('被控端'));
    expect(blocked.canSelectStandardColor, isTrue);
    const busy = SessionMediaState(
      binding: 17, trueColorRequested: true, colorSwitchUnavailable: 'authentication_throttled',
    );
    expect(busy.canSelectStandardColor, isFalse);
    expect(busy.canSelectTrueColor, isFalse);
    expect(const SessionMediaState().canSelectTrueColor, isFalse);
  });

  test('a stale color menu cannot change the replacement session', () {
    final ctrl = _FormatController();
    addTearDown(ctrl.dispose);
    final old = ctrl.current.activeSession!;
    ctrl.publish(const SessionMediaState(binding: 18, chroma: '420'));
    ctrl.setSessionTrueColor(old, true);
    expect(ctrl.requests, isEmpty);
    expect(ctrl.current.latestToast?.title, contains('会话已更换'));
  });

  const device = DeviceEntry(id: _id, displayName: 'Test host');
  const other = DeviceEntry(id: 'other', displayName: 'Other host');
  test('saved custom size follows late host capabilities exactly once', () {
    const media = SessionMediaState(binding: 28);
    final ctrl = _FormatController();
    addTearDown(ctrl.dispose);
    ctrl.saveRouteProfiles(device, const {
      'direct': RouteQuality(1, 75, customBps: 22000000, size: (2560, 1440)),
    });
    ctrl.publish(media, resolution: false);
    ctrl.refreshRoute();
    expect(ctrl.requests.single.containsKey('width'), isFalse);
    ctrl.publish(media);
    ctrl.refreshRoute();
    ctrl.refreshRoute();
    expect(ctrl.requests, hasLength(2));
    expect(ctrl.requests.last, {
      'op': 'set_bitrate', 'bps': 22000000, 'custom': true,
      'width': 2560, 'height': 1440, 'media_binding': 28,
    });
  });

  test('address family and resolution requests are bound to the live session', () {
    final ctrl = _FormatController();
    addTearDown(ctrl.dispose);
    ctrl.refreshRoute();
    final session = ctrl.current.activeSession!;
    ctrl.setSessionIpFamily(session, 3);
    ctrl.setSessionIpFamily(session, 0);
    ctrl.setSessionResolution((2001, 900), mbps: 21);
    expect(ctrl.requests, isEmpty);
    ctrl.setSessionResolution((1920, 1080), mbps: 21);
    ctrl.setSessionIpFamily(session, 6);
    ctrl.publish(const SessionMediaState(binding: 18));
    ctrl.setSessionIpFamily(session, 4);
    expect(ctrl.requests, [
      {'op':'set_bitrate','custom':true,'bps':21000000,'width':1920,'height':1080,'media_binding':17},
      {'op':'set_ip_family','ip_family':6,'media_binding':17},
    ]);
    expect(ctrl.deviceIpFamily(device), 0);
  });

  test('negotiated LAN restores the saved color once and ignores a stale peer', () async {
    final ctrl = _FormatController();
    addTearDown(ctrl.dispose);
    ctrl.saveRouteProfiles(device, const {'lan': RouteQuality(0,120,trueColor:false)});
    ctrl.publish(const SessionMediaState(binding: 17,trueColorRequested:true), route:'lan');
    ctrl.refreshRoute();
    ctrl.publish(const SessionMediaState(binding: 18,trueColorRequested:true), route:'lan');
    ctrl.refreshRoute();
    await Future<void>.delayed(Duration.zero);
    ctrl.publish(const SessionMediaState(binding: 19,trueColorRequested:true), route:'lan');
    ctrl.refreshRoute();
    await Future<void>.delayed(Duration.zero);
    expect(ctrl.requests, [{'op':'set_true_color','enabled':false,'media_binding':18}]);
  });


  test('only an accepted 4:2:0 request clears the current route HDR preference', () async {
    final ctrl = _FormatController(media: const SessionMediaState(
      binding: 17, chroma: '444', trueColorRequested: true, hdrRequested: true,
    ));
    addTearDown(ctrl.dispose);
    const profiles = {
      'direct': RouteQuality(0, 120, hdr: true),
      'lan': RouteQuality(1, 60, hdr: true),
    };
    ctrl.saveRouteProfiles(device, profiles);
    ctrl.saveRouteProfiles(other, profiles);
    ctrl.refreshRoute();
    final session = ctrl.current.activeSession!;
    ctrl.rejectSwitch = true;
    ctrl.setSessionTrueColor(session, false);
    expect(ctrl.deviceQuality(device, 'direct').hdr, isTrue);
    ctrl.rejectSwitch = false;
    ctrl.setSessionTrueColor(session, false);
    final saved = ctrl.deviceQuality(device, 'direct');
    expect((saved.preset, saved.fps, saved.hdr), (0, 120, false));
    expect(ctrl.deviceQuality(device, 'lan').hdr, isTrue);
    expect(ctrl.deviceQuality(other, 'direct').hdr, isTrue);
    ctrl.publish(const SessionMediaState(binding: 18, chroma: '420'));
    ctrl.refreshRoute();
    await Future<void>.delayed(Duration.zero);
    expect(ctrl.requests.map((r) => r['op']), ['set_true_color', 'set_true_color']);
    expect(ctrl.current.activeSessionId, _id);
  });

  test('choosing 4:2:0 without saved HDR leaves the route profile unset', () {
    final ctrl = _FormatController(media: const SessionMediaState(
      binding: 17, chroma: '444', trueColorRequested: true,
    ));
    addTearDown(ctrl.dispose);
    ctrl.refreshRoute();
    ctrl.setSessionTrueColor(ctrl.current.activeSession!, false);
    final saved = ctrl.deviceQuality(device, 'direct');
    expect(saved.hdr, isNull);
    expect(saved.fps, device.preferredFps);
  });

  Future<void> mount(WidgetTester tester, _FormatController ctrl) async {
    tester.view.physicalSize = const Size(1200, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => ctrl)],
        child: ShadApp(
          theme: buildFarlinkTheme(Brightness.light),
          home: ControlCenterMenu(
            anchor: const Rect.fromLTWH(45, 20, 70, 32),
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
      ),
    );
    await tester.pumpAndSettle();
  }

  testWidgets('bitrate drag previews locally and commits once on release',
      variant: const TargetPlatformVariant({TargetPlatform.windows, TargetPlatform.linux}),
      (tester) async {
    final ctrl = _FormatController();
    await mount(tester, ctrl);
    await tester.tap(find.text('画质'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('自定义码率'));
    await tester.pumpAndSettle();
    final slider = find.byWidgetPredicate((w) => w is fluent.Slider || w is ShadSlider);
    final rect = tester.getRect(slider);
    final gesture = await tester.startGesture(rect.centerLeft + Offset(rect.width * .3, 0));
    await tester.pump(const Duration(milliseconds: 150));
    for (final factor in [.5, .6, .7, .8]) {
      await gesture.moveTo(rect.centerLeft + Offset(rect.width * factor, 0));
      await tester.pump(const Duration(milliseconds: 40));
    }
    expect(ctrl.requests, isEmpty);
    final label = tester.widget<Text>(find.textContaining(RegExp(r'^\d+ Mbps$')));
    final mbps = int.parse(label.data!.split(' ').first);
    expect(mbps, greaterThan(250));
    await gesture.up();
    await tester.pumpAndSettle();
    expect(ctrl.requests.single['op'], 'set_bitrate');
    expect(ctrl.requests.single['bps'], mbps * 1000000);
  });

  testWidgets('desktop switches chroma in the current session and preserves HDR controls',
      variant: const TargetPlatformVariant({TargetPlatform.windows, TargetPlatform.linux}),
      (tester) async {
    final ctrl = _FormatController();
    await mount(tester, ctrl);
    await tester.tap(find.text('画质'));
    await tester.pumpAndSettle();
    expect(find.text('4:4:4'), findsOneWidget);
    expect(find.text('4:2:0'), findsOneWidget);
    expect(find.text('常规色彩'), findsOneWidget);
    await tester.ensureVisible(find.text('真彩'));
    await tester.tap(find.text('真彩'));
    await tester.pumpAndSettle();
    expect(ctrl.requests, [
      {'op': 'set_true_color', 'enabled': true, 'media_binding': 17},
    ]);
    expect(ctrl.current.activeSession?.media.chroma, 'unknown');
    expect(ctrl.current.activeSession?.media.trueColorRequested, isFalse);
    ctrl.publish(const SessionMediaState(
      binding: 18, trueColorRequested: true, chroma: '444', hdrRequested: true, hdrActive: true,
    ));
    await tester.pumpAndSettle();
    expect(find.textContaining('切换将关闭 HDR'), findsOneWidget);
    await tester.ensureVisible(find.text('常规色彩'));
    await tester.tap(find.text('常规色彩'));
    await tester.pumpAndSettle();
    expect(ctrl.requests.last, {'op': 'set_true_color', 'enabled': false, 'media_binding': 18});
    ctrl.publish(const SessionMediaState(binding: 19, chroma: '420'));
    await tester.pumpAndSettle();
    await tester.ensureVisible(find.text('HDR'));
    await tester.tap(find.text('HDR'));
    await tester.pumpAndSettle();
    expect(ctrl.requests.last, {'op': 'set_hdr', 'enabled': true, 'media_binding': 19});
    expect(ctrl.requests, hasLength(3));
    expect(ctrl.current.sessionOverrides, isEmpty);
  });

  testWidgets('AppKit receives the actual format and can retry a downgraded offer',
      variant: const TargetPlatformVariant({TargetPlatform.macOS}), (tester) async {
    const channel = MethodChannel('cn.farlink.app/control-menu');
    final messenger = tester.binding.defaultBinaryMessenger;
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final ctrl = _FormatController(media: const SessionMediaState(
      binding: 21, chroma: '420', trueColorRequested: true, trueColorResult: 'host_sent_420',
    ));
    final rows = <String, Map<dynamic, dynamic>>{};
    messenger.setMockMethodCallHandler(channel, (call) async {
      if (call.method == 'available') return true;
      if (call.method != 'show') return null;
      final args = call.arguments as Map;
      final quality = (args['items'] as List).whereType<Map>().singleWhere((r) => r['label'] == '画质');
      for (final row in (quality['children'] as List).whereType<Map>()) {
        if (row['label'] is String) rows[row['label'] as String] = row;
      }
      return {'token': args['token'], 'selected': rows['真彩']?['id']};
    });
    await mount(tester, ctrl);
    expect(rows['真彩']?['checked'], isFalse);
    expect(rows['真彩']?['tag'], '4:4:4');
    expect(rows['真彩']?['enabled'], isTrue);
    expect(rows['常规色彩']?['checked'], isTrue);
    expect(rows['常规色彩']?['tag'], '4:2:0');
    expect(ctrl.requests, [
      {'op': 'set_true_color', 'enabled': true, 'media_binding': 21},
    ]);
  });
}

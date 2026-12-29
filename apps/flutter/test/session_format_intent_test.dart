import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/control_center_menu.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _id = 'format-test-peer';

class _FormatController extends FarlinkController {
  _FormatController({SessionMediaState media = const SessionMediaState(binding: 17,
      hdrUnavailable: 'hdr_output_unavailable', turnUnavailable: 'signaling_unavailable')})
      : super(autoStartCore: false) {
    publish(media);
  }

  void publish(SessionMediaState media) {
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
            media: media,
          ),
        ],
      ),
    );
  }

  final requests = <Map<String, dynamic>>[];
  final permission = Completer<bool>();
  FarlinkAppState get current => state;

  @override
  Future<bool> requestSessionMicrophonePermission() => permission.future;

  @override
  Map<String, dynamic> sendSessionMediaRequest(String id, Map<String, dynamic> request) {
    requests.add(request);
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

  test('grant after window blur cannot start microphone uplink', () async {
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
  testWidgets('desktop requests true color and toggles HDR', (
    tester,
  ) async {
    tester.view.physicalSize = const Size(1200, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    final ctrl = _FormatController();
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
    await tester.tap(find.text('画质'));
    await tester.pumpAndSettle();
    expect(find.text('4:4:4'), findsNothing);
    expect(find.text('真彩'), findsNothing);
    expect(find.text('常规色彩'), findsNothing);

    await tester.ensureVisible(find.text('HDR'));
    await tester.tap(find.text('HDR'));
    await tester.pumpAndSettle();
    expect(ctrl.requests, [
      {'op': 'set_hdr', 'enabled': true, 'media_binding': 17},
    ]);
    expect(ctrl.current.activeSession?.media.chroma, 'unknown');

    expect(ctrl.current.activeSession?.media.trueColorRequested, isFalse);
    expect(ctrl.current.sessionOverrides, isEmpty);
  });
}

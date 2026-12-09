import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:farlink_app/ui/session/session_network_panel.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

const _channel = MethodChannel('cn.farlink.app/native');

class _FakeMobile {
  _FakeMobile(this.tester, String platform) {
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(_channel, (call) async {
      switch (call.method) {
        case 'mobileStart':
          return startup.future;
        case 'mobileConnect':
          final attempt = call.arguments['attempt'] as int;
          expect(attempt, greaterThan(latestAttempt));
          latestAttempt = attempt;
          return (textures[attempt] = Completer<int>()).future;
        case 'mobileDisconnect':
          await disconnect?.future;
          return null;
        case 'mobileCommand':
          return true;
        case 'mobileStop':
          stops++;
          return null;
        default:
          throw StateError('Unexpected native call: ${call.method}');
      }
    });
    addTearDown(() => messenger.setMockMethodCallHandler(_channel, null));
    controller = FarlinkController(mobilePlatformForTesting: platform);
    removeListener = controller.addListener((next) {
      current = next;
      publications++;
    });
  }

  final WidgetTester tester;
  final startup = Completer<Map<String, dynamic>>();
  final textures = <int, Completer<int>>{};
  Completer<void>? disconnect;
  int latestAttempt = 0;
  int publications = 0;
  int stops = 0;
  late FarlinkAppState current;
  late FarlinkController controller;
  late void Function() removeListener;

  Future<void> mount() async {
    tester.view.physicalSize = const Size(860, 700);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pump();
  }

  Future<void> signal(String status, String id) =>
      emit('mobileSignal', {'status': status, 'deviceId': id});

  Future<void> notice(Map<String, Object?> values, {int? attempt}) =>
      emit('mobileSession', {'attempt': attempt ?? latestAttempt, ...values});

  Future<void> emit(String method, Map<String, Object?> args) async {
    final codec = _channel.codec;
    final reply = await tester.binding.defaultBinaryMessenger
        .handlePlatformMessage(
          _channel.name,
          codec.encodeMethodCall(MethodCall(method, args)),
          null,
        );
    if (reply != null) codec.decodeEnvelope(reply);
  }

  Future<void> dispose() async {
    removeListener();
    await tester.pumpWidget(const SizedBox.shrink());
    await tester.pump();
    expect(stops, 1);
  }
}

void main() {
  for (final platform in ['android', 'ios']) {
    testWidgets(
      '$platform native notice bursts keep first-frame, stats and transitions',
      (tester) async {
        final mobile = _FakeMobile(tester, platform);
        await mobile.mount();
        await mobile.signal('connecting', '');
        expect(mobile.current.snapshot.coreLoaded, isFalse);
        expect(mobile.current.snapshot.local.platform, platform);
        mobile.startup.complete({'host': 'signal.example.test', 'port': 443});
        await tester.pumpAndSettle();
        expect(mobile.current.snapshot.coreLoaded, isTrue);
        expect(mobile.current.snapshot.local.serverHost, 'signal.example.test');
        expect(mobile.current.snapshot.permissions.requiresGuide, isFalse);
        await mobile.signal('connected', 'local-42');
        final beforeRepeatedIdentity = mobile.publications;
        await mobile.signal('connected', 'local-42');
        expect(mobile.publications, beforeRepeatedIdentity + 1);
        expect(mobile.current.snapshot.local.deviceId, 'local-42');
        final localSnapshot = mobile.current.snapshot;

        final connect = mobile.controller.connectById(
          remoteId: 'first-peer',
          password: 'demo',
        );
        await tester.pump();
        final attempt = mobile.latestAttempt;
        expect(attempt, 1);
        final beforeConnecting = mobile.publications;
        await mobile.notice({'status': 'connecting'});
        expect(mobile.publications, beforeConnecting + 1);
        await mobile.notice({'status': 'connected'});
        await mobile.notice({'width': 1280, 'height': 720});
        await mobile.notice({
          'displayName': 'Remote display',
          'displayCount': 2,
          'platform': 'windows',
        });
        await tester.pumpAndSettle();
        expect(mobile.current.activeSession!.isConnected, isTrue);
        expect(mobile.current.activeSession!.displayName, 'Remote display');
        expect(mobile.current.activeSession!.displayCount, 2);
        expect(find.byType(ControlDeviceView), findsOneWidget);
        expect(find.byType(Texture), findsNothing);

        mobile.textures[attempt]!.complete(12);
        await connect;
        await tester.pumpAndSettle();
        expect(tester.widget<Texture>(find.byType(Texture)).textureId, 12);
        expect(mobile.current.snapshot, same(localSnapshot));
        mobile.controller.toggleStatsOverlay();
        await mobile.notice({'privacyAvailable': true, 'privacyActive': true});
        await mobile.notice({'fps': 60});
        await mobile.notice({
          'traversal': 'relay',
          'rtt_ms': 8.0,
          'encrypted': true,
        });
        await tester.pumpAndSettle();
        final panel = find.byType(SessionNetworkPanel);
        expect(
          find.descendant(of: panel, matching: find.text('60 fps')),
          findsOneWidget,
        );
        expect(
          find.descendant(of: panel, matching: find.text('开启')),
          findsOneWidget,
        );

        final unchanged = platform == 'android'
            ? {'privacyAvailable': true, 'privacyActive': true}
            : {'fps': 60};
        final before = mobile.publications;
        for (var i = 0; i < 8; i++) {
          await mobile.notice(unchanged);
          await mobile.notice({
            'traversal': 'direct',
            'rtt_ms': (i + 1).toDouble(),
          });
        }
        expect(mobile.publications - before, 8);
        expect(mobile.current.activeSession!.network.rttMs, 8.0);
        expect(mobile.current.activeSession!.traversal, 'direct');

        final beforeMixed = mobile.publications;
        await mobile.notice({'fps': 60, 'rtt_ms': 8.0, 'traversal': 'direct'});
        expect(mobile.publications, beforeMixed + 1);
        await mobile.notice({'fps': 57});
        await mobile.notice({'privacyAvailable': true, 'privacyActive': false});
        await mobile.notice({'rtt_ms': null});
        await tester.pumpAndSettle();
        expect(mobile.current.activeSession!.network.rttMs, isNull);
        expect(mobile.current.activeSession!.privacyActive, isFalse);
        expect(
          find.descendant(of: panel, matching: find.text('关闭')),
          findsOneWidget,
        );
        expect(
          find.descendant(of: panel, matching: find.text('57 fps')),
          findsOneWidget,
        );

        final beforeFailures = mobile.publications;
        await mobile.notice({'status': 'failed', 'credentialRejected': true});
        await mobile.notice({'status': 'failed', 'credentialRejected': true});
        expect(mobile.publications, beforeFailures + 2);
        await tester.pumpAndSettle();
        expect(find.text('身份验证失败'), findsOneWidget);
        await mobile.dispose();
      },
    );
  }

  for (final platform in ['android', 'ios']) {
    testWidgets(
      '$platform notices are scoped to the attempt even around texture replies',
      (tester) async {
        final mobile = _FakeMobile(tester, platform);
        mobile.startup.complete({'host': 'signal.example.test', 'port': 443});
        await mobile.mount();
        await tester.pumpAndSettle();
        final formerConnect = mobile.controller.connectById(
          remoteId: 'former',
          password: 'demo',
        );
        await tester.pump();
        final first = mobile.latestAttempt;
        await mobile.notice({'fps': 60});
        await mobile.notice({'privacyAvailable': true, 'privacyActive': true});

        mobile.disconnect = Completer<void>();
        final disconnect = mobile.controller.disconnectActiveSession();
        await tester.pump();
        final beforeStale = mobile.current;
        await mobile.notice({
          'status': 'failed',
          'credentialRejected': true,
        }, attempt: first);
        await mobile.emit('mobileSession', {'status': 'failed'});
        await mobile.emit('mobileSession', {
          'attempt': 'bad',
          'status': 'failed',
        });
        expect(mobile.current, same(beforeStale));
        mobile.disconnect!.complete();
        await disconnect;

        final currentConnect = mobile.controller.connectById(
          remoteId: 'current',
          password: 'demo',
        );
        await tester.pump();
        final second = mobile.latestAttempt;
        expect(second, first + 1);
        mobile.textures[first]!.complete(9);
        await formerConnect;
        expect(mobile.current.activeTextureId, isNull);
        expect(mobile.current.activeSessionId, 'current');
        final beforeMixedGenerations = mobile.current;
        await mobile.notice({'fps': 27}, attempt: first);
        expect(mobile.current, same(beforeMixedGenerations));

        await mobile.notice({'fps': 60});
        await mobile.notice({'privacyAvailable': true, 'privacyActive': true});
        expect(mobile.current.activeSession!.fps, 60);
        expect(mobile.current.activeSession!.privacyActive, isTrue);
        await mobile.notice({
          'status': 'connected',
          'width': 640,
          'height': 480,
        });
        mobile.textures[second]!.complete(22);
        await currentConnect;
        await tester.pumpAndSettle();
        expect(tester.widget<Texture>(find.byType(Texture)).textureId, 22);
        await mobile.dispose();
      },
    );
  }
}

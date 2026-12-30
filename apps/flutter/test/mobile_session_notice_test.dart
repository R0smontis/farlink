import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/main.dart';
import 'package:farlink_app/ui/session/control_device_view.dart';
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
        case 'mobileUpdateFrame':
          frozenAttempts.add(call.arguments['attempt'] as int);
          return null;
        case 'mobileDisconnect':
          final attempt = call.arguments['attempt'] as int;
          disconnectAttempts.add(attempt);
          await (attemptDisconnects[attempt] ?? disconnect)?.future;
          return null;
        case 'mobileCommand':
          if (call.arguments['action'] == 'releaseInput') {
            releasedAttempts.add(call.arguments['attempt'] as int);
          }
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
  final attemptDisconnects = <int, Completer<void>>{};
  final disconnectAttempts = <int>[];
  final frozenAttempts = <int>[];
  final releasedAttempts = <int>[];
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
  testWidgets('Android host end is a normal close without a retry', (
    tester,
  ) async {
    final mobile = await _connectedMobile(tester, 'android');
    await tester.tap(find.text('键盘'));
    await tester.pumpAndSettle();
    expect(find.byKey(const ValueKey('mobile-uu-keyboard')), findsOneWidget);
    await mobile.notice({'status': 'closed', 'host_disconnected': true});
    await tester.pump(const Duration(seconds: 1));
    expect(mobile.current.activeSession!.hostDisconnected, isTrue);
    expect(find.text('对方已结束本次远程会话'), findsOneWidget);
    expect(find.text('重新连接'), findsNothing);
    expect(find.text('连接失败'), findsNothing);
    expect(find.byKey(const ValueKey('mobile-uu-keyboard')), findsNothing);
    expect(find.byKey(const ValueKey('session-network-hud')), findsNothing);
    expect(mobile.disconnectAttempts, isEmpty);
    await mobile.dispose();
  });

  testWidgets('an unsaved mobile login never promises unattended recovery', (
    tester,
  ) async {
    final mobile = await _connectedMobile(tester, 'android');
    await mobile.notice({
      'host_update': {'retry_after_ms': 500},
    });
    await tester.pump();
    expect(find.text('更新后请在此窗口重新验证'), findsOneWidget);
    await mobile.notice({'status': 'disconnected'});
    await tester.pump(const Duration(seconds: 2));
    await tester.pump();
    expect(mobile.latestAttempt, 1);
    expect(find.text('重新连接'), findsOneWidget);
    await mobile.dispose();
  });

  for (final platform in ['android', 'ios']) {
    testWidgets(
      '$platform update retries a temporary outage on the same page',
      (tester) async {
        final mobile = await _connectedMobile(
          tester,
          platform,
          remembered: true,
        );
        final original = tester.element(find.byType(ControlDeviceView));
        final epoch = mobile.controller.sessionEpoch;
        await mobile.notice({
          'host_update': {'retry_after_ms': 500, 'window_ms': 60000},
        });
        await tester.pump();
        expect(find.text('对端更新中'), findsOneWidget);
        await mobile.notice({'status': 'closed', 'host_disconnected': true});
        await tester.pump(const Duration(milliseconds: 550));
        await tester.pump();
        expect(mobile.latestAttempt, 2);
        expect(mobile.disconnectAttempts, [1]);
        await mobile.notice({'status': 'failed', 'error': 'socket closed'});
        mobile.textures[2]!.completeError(
          PlatformException(
            code: 'connection_failed',
            message: 'socket closed',
          ),
        );
        await tester.pump();
        expect(find.text('连接失败'), findsNothing);
        expect(find.text('对端更新中'), findsOneWidget);
        await tester.pump(const Duration(milliseconds: 1600));
        await tester.pump();
        expect(mobile.latestAttempt, 3);
        expect(mobile.disconnectAttempts, [1, 2]);
        expect(mobile.frozenAttempts, [1]);
        await mobile.notice({
          'status': 'closed',
          'host_disconnected': true,
        }, attempt: 1);
        await _finishMobileRegistration(mobile, 3, 17);
        await tester.pump();
        await tester.pump(const Duration(milliseconds: 350));
        expect(mobile.controller.sessionEpoch, epoch);
        expect(tester.element(find.byType(ControlDeviceView)), same(original));
        expect(mobile.current.activeSession!.isConnected, isTrue);
        expect(tester.widget<Texture>(find.byType(Texture)).textureId, 17);
        await mobile.dispose();
      },
    );

    testWidgets(
      '$platform ignores late texture registration after the update deadline',
      (tester) async {
        final mobile = await _connectedMobile(
          tester,
          platform,
          remembered: true,
        );
        final original = tester.element(find.byType(ControlDeviceView));
        await mobile.notice({
          'host_update': {'retry_after_ms': 500, 'window_ms': 15000},
        });
        await tester.pump();
        await mobile.notice({'status': 'disconnected'});
        await tester.pump(const Duration(milliseconds: 600));
        await tester.pump();
        expect(mobile.latestAttempt, 2);
        await tester.pump(const Duration(seconds: 15));
        await tester.pump();
        expect(mobile.disconnectAttempts, [1, 2]);
        expect(mobile.controller.retryingSession, isFalse);
        await _finishMobileRegistration(mobile, 2, 42);
        await tester.pump(const Duration(seconds: 3));
        expect(mobile.current.activeTextureId, isNull);
        expect(mobile.current.activeSession!.isFailed, isTrue);
        expect(tester.element(find.byType(ControlDeviceView)), same(original));
        expect(find.text('重新连接'), findsOneWidget);
        expect(mobile.latestAttempt, 2);
        await mobile.dispose();
      },
    );

    testWidgets('$platform close while replacing an update transport wins', (
      tester,
    ) async {
      final mobile = await _connectedMobile(tester, platform, remembered: true);
      final ack = mobile.attemptDisconnects[1] = Completer<void>();
      await mobile.notice({
        'host_update': {'retry_after_ms': 500},
      });
      await tester.pump();
      await mobile.notice({'status': 'disconnected'});
      await tester.pump(const Duration(milliseconds: 600));
      expect(mobile.disconnectAttempts, [1]);
      await mobile.controller.disconnectActiveSession();
      ack.complete();
      await tester.pump(const Duration(seconds: 4));
      expect(mobile.current.activeSession, isNull);
      expect(mobile.latestAttempt, 1);
      await mobile.dispose();
    });

    testWidgets(
      '$platform native notice bursts keep first-frame, stats and transitions',
      (tester) async {
        final mobile = _FakeMobile(tester, platform);
        await mobile.mount();
        await mobile.signal('connecting', '');
        expect(mobile.current.snapshot.coreLoaded, isFalse);
        expect(mobile.current.snapshot.local.platform, platform);
        const localVersion = '1.8.1-pre.108.2';
        const remoteVersion = '1.8.1-pre.108.10';
        mobile.startup.complete({
          'host': 'signal.example.test',
          'port': 443,
          'app_version': localVersion,
        });
        await tester.pump(const Duration(milliseconds: 120));
        expect(mobile.current.snapshot.coreLoaded, isTrue);
        expect(mobile.current.snapshot.local.serverHost, 'signal.example.test');
        expect(mobile.current.snapshot.permissions.requiresGuide, isFalse);
        await mobile.signal('connected', 'local-42');
        final beforeRepeatedIdentity = mobile.publications;
        await mobile.signal('connected', 'local-42');
        expect(mobile.publications, beforeRepeatedIdentity + 1);
        expect(mobile.current.snapshot.local.deviceId, 'local-42');
        expect(mobile.current.snapshot.local.version, localVersion);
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
          'remote_version': remoteVersion,
          'displayCount': 2,
          'platform': 'windows',
        });
        await tester.pump(const Duration(milliseconds: 120));
        expect(mobile.current.activeSession!.isConnected, isTrue);
        expect(mobile.current.activeSession!.displayName, 'Remote display');
        expect(mobile.current.activeSession!.displayCount, 2);
        expect(find.byType(ControlDeviceView), findsOneWidget);
        expect(find.byType(Texture), findsNothing);

        mobile.textures[attempt]!.complete(12);
        await connect;
        await tester.pump(const Duration(milliseconds: 120));
        expect(tester.widget<Texture>(find.byType(Texture)).textureId, 12);
        expect(mobile.current.snapshot, same(localSnapshot));
        await tester.tap(find.text('操作'));
        await tester.pump(const Duration(milliseconds: 120));
        await tester.tap(find.text('网络状态'));
        await tester.pump();
        await mobile.notice({'privacyAvailable': true, 'privacyActive': true});
        await mobile.notice({'fps': 60});
        await mobile.notice({
          'traversal': 'relay',
          'rtt_ms': 8.0,
          'encrypted': true,
        });
        await tester.pump(const Duration(milliseconds: 120));
        expect(find.text('60 fps'), findsOneWidget);
        for (final version in [localVersion, remoteVersion]) {
          final label = tester.widget<Text>(find.text(version));
          expect(label.softWrap, isTrue);
          expect(label.maxLines, isNull);
        }
        expect(
          mobile.controller.sessionNetworkSummary(),
          contains('控制端版本: $localVersion | 客户端版本: $remoteVersion'),
        );
        expect(find.text('开启'), findsOneWidget);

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
        await tester.pump(const Duration(milliseconds: 120));
        expect(mobile.current.activeSession!.network.rttMs, isNull);
        expect(mobile.current.activeSession!.privacyActive, isFalse);
        expect(find.text('关闭'), findsOneWidget);
        expect(find.text('57 fps'), findsOneWidget);

        final beforeFailures = mobile.publications;
        await mobile.notice({'status': 'failed', 'credentialRejected': true});
        await mobile.notice({'status': 'failed', 'credentialRejected': true});
        expect(mobile.publications, beforeFailures + 2);
        await tester.pump(const Duration(milliseconds: 120));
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
        await tester.pump(const Duration(milliseconds: 120));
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
        await tester.pump(const Duration(milliseconds: 120));
        expect(tester.widget<Texture>(find.byType(Texture)).textureId, 22);
        await mobile.dispose();
      },
    );
  }

  for (final platform in ['android', 'ios']) {
    testWidgets(
      '$platform delayed close cannot remove the next view for the same peer',
      (tester) async {
        final mobile = await _connectedMobile(tester, platform);
        final old = mobile.latestAttempt;
        final closeAck = mobile.attemptDisconnects[old] = Completer<void>();

        // Repeatedly clicking the real terminal-view button can return home
        // before the first asynchronous platform close acknowledgement.
        await mobile.notice({'status': 'disconnected'});
        await tester.pump(const Duration(milliseconds: 120));
        final back = find.text('返回列表');
        expect(back, findsOneWidget);
        await tester.tap(back);
        await tester.pump(const Duration(milliseconds: 120));
        expect(back, findsOneWidget);
        await tester.tap(back);
        await tester.pump(const Duration(milliseconds: 120));
        expect(find.byType(ControlDeviceView), findsNothing);
        expect(mobile.disconnectAttempts, [old]);

        final connected = mobile.controller.connectById(
          remoteId: 'same-peer',
          password: 'synthetic',
        );
        await tester.pump();
        final next = mobile.latestAttempt;
        expect(next, old + 1);

        // No reordered platform replies are required: the old close ack can
        // arrive before the second registration result.
        closeAck.complete();
        await tester.pump(const Duration(milliseconds: 120));
        final afterOldAck = mobile.current;
        await _finishMobileRegistration(mobile, next, 32);
        await connected;
        await tester.pump(const Duration(milliseconds: 120));

        expect(afterOldAck.activeSessionId, 'same-peer');
        expect(afterOldAck.activeTextureId, isNull);
        expect(tester.widget<Texture>(find.byType(Texture)).textureId, 32);
        expect(mobile.disconnectAttempts, [old]);
        await mobile.dispose();
      },
    );

    for (final nextPeer in ['same-peer', 'different-peer']) {
      testWidgets(
        '$platform connected $nextPeer replacement survives old close',
        (tester) async {
          final mobile = await _connectedMobile(tester, platform);
          final old = mobile.latestAttempt;
          final closeAck = mobile.attemptDisconnects[old] = Completer<void>();
          mobile.controller.sendMouse(actionFlag: 1, normX: .5, normY: .5);
          await tester.pump();
          final closing = mobile.controller.disconnectActiveSession();
          await tester.pump();
          await mobile.controller.disconnectActiveSession();
          expect(mobile.disconnectAttempts, [old]);
          expect(mobile.releasedAttempts, [old]);

          final replacement = mobile.controller.connectById(
            remoteId: nextPeer,
            password: 'synthetic',
          );
          await tester.pump();
          final next = mobile.latestAttempt;
          await _finishMobileRegistration(mobile, next, 32);
          await replacement;
          await tester.pump(const Duration(milliseconds: 120));
          expect(tester.widget<Texture>(find.byType(Texture)).textureId, 32);

          closeAck.complete();
          await closing;
          await tester.pump(const Duration(milliseconds: 120));

          expect(mobile.current.activeSessionId, nextPeer);
          expect(tester.widget<Texture>(find.byType(Texture)).textureId, 32);
          expect(mobile.disconnectAttempts, [old]);
          expect(mobile.releasedAttempts, [old]);
          await mobile.dispose();
        },
      );
    }

    for (final replacementOutcome in ['failed', 'rejected', 'cancelled']) {
      testWidgets(
        '$platform old close cannot retire a $replacementOutcome replacement',
        (tester) async {
          final mobile = await _connectedMobile(tester, platform);
          final old = mobile.latestAttempt;
          final closeAck = mobile.attemptDisconnects[old] = Completer<void>();
          final closing = mobile.controller.disconnectActiveSession();
          await tester.pump();
          await mobile.controller.disconnectActiveSession();
          final replacement = mobile.controller.connectById(
            remoteId: 'same-peer',
            password: 'synthetic',
          );
          await tester.pump();
          final next = mobile.latestAttempt;
          expect(next, old + 1);
          final cancel = replacementOutcome == 'cancelled';
          Completer<void>? replacementAck;
          Future<void>? replacementClose;

          switch (replacementOutcome) {
            case 'failed':
              mobile.textures[next]!.completeError(
                PlatformException(code: 'synthetic_registration_failure'),
              );
              await replacement;
            case 'rejected':
              await mobile.notice({
                'status': 'failed',
                'credentialRejected': true,
              }, attempt: next);
              mobile.textures[next]!.complete(32);
              await replacement;
            case 'cancelled':
              replacementAck = mobile.attemptDisconnects[next] =
                  Completer<void>();
              replacementClose = mobile.controller.disconnectActiveSession();
              await tester.pump();
          }
          await tester.pump(const Duration(milliseconds: 120));

          closeAck.complete();
          await closing;
          await tester.pump(const Duration(milliseconds: 120));
          final afterOldAck = mobile.current;
          final hadTextureAfterOldAck = find
              .byType(Texture)
              .evaluate()
              .isNotEmpty;

          if (cancel) {
            // Complete the replacement's own close and then its stale
            // outstanding registration. All mock operations retire cleanly.
            replacementAck!.complete();
            await replacementClose;
            mobile.textures[next]!.complete(32);
            await replacement;
            await tester.pump(const Duration(milliseconds: 120));
            expect(mobile.current.activeSessionId, isNull);
            expect(mobile.current.activeTextureId, isNull);
          } else {
            expect(mobile.current.activeSession?.isFailed, isTrue);
            expect(
              mobile.current.activeSession?.credentialRejected,
              replacementOutcome == 'rejected',
            );
          }
          expect(afterOldAck.activeSessionId, 'same-peer');
          expect(hadTextureAfterOldAck, isFalse);
          expect(find.byType(Texture), findsNothing);
          expect(mobile.disconnectAttempts, cancel ? [old, next] : [old]);
          await mobile.dispose();
        },
      );
    }

    testWidgets(
      '$platform ordinary acknowledged close still removes the active texture',
      (tester) async {
        final mobile = await _connectedMobile(tester, platform);
        final current = mobile.latestAttempt;
        final ack = mobile.attemptDisconnects[current] = Completer<void>();
        final closing = mobile.controller.disconnectActiveSession();
        await tester.pump();
        expect(mobile.disconnectAttempts, [current]);
        ack.complete();
        await closing;
        await tester.pump(const Duration(milliseconds: 120));
        expect(mobile.current.activeSessionId, isNull);
        expect(mobile.current.activeTextureId, isNull);
        expect(find.byType(Texture), findsNothing);
        expect(find.byType(ControlDeviceView), findsNothing);
        await mobile.dispose();
      },
    );
  }
}

Future<_FakeMobile> _connectedMobile(
  WidgetTester tester,
  String platform, {
  bool remembered = false,
}) async {
  final mobile = _FakeMobile(tester, platform);
  mobile.startup.complete({
    'host': 'signal.example.test',
    'port': 443,
    if (remembered)
      'devices': [
        {'id': 'same-peer', 'has_saved_password': true},
      ],
  });
  await mobile.mount();
  await tester.pump(const Duration(milliseconds: 120));
  final connecting = mobile.controller.connectById(
    remoteId: 'same-peer',
    password: 'synthetic',
  );
  await tester.pump();
  await _finishMobileRegistration(mobile, mobile.latestAttempt, 12);
  await connecting;
  await tester.pump(const Duration(milliseconds: 120));
  expect(tester.widget<Texture>(find.byType(Texture)).textureId, 12);
  return mobile;
}

Future<void> _finishMobileRegistration(
  _FakeMobile mobile,
  int attempt,
  int texture,
) async {
  await mobile.notice({
    'status': 'connected',
    'width': 640,
    'height': 480,
  }, attempt: attempt);
  mobile.textures[attempt]!.complete(texture);
}

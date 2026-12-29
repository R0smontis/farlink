import 'dart:convert';
import 'dart:io';

import 'package:farlink_app/core/app_access_lock.dart';
import 'package:farlink_app/core/connection_history.dart';
import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/incoming_session.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

const _channel = MethodChannel('cn.farlink.app/connection-history');
const _start = 1796000000000;
const _lock = AppLockState(
  enabled: true,
  locked: true,
  idleMinutes: 5,
  lockOnStart: false,
  storageError: false,
);

RemoteSessionState outbound({
  String peer = '123456789',
  String name = '工作站',
  int binding = 91,
  String status = 'connected',
  int elapsed = 16,
  String lanId = '',
}) => RemoteSessionState(
  remoteId: peer,
  displayName: name,
  status: status,
  elapsedSeconds: elapsed,
  media: SessionMediaState(binding: binding),
  connectionDetail: '192.0.2.55:12345',
  lanDeviceId: lanId,
);

IncomingSession inbound({
  int ticket = 123,
  bool files = false,
  bool watch = false,
  String display = '',
}) => IncomingSession(
  remoteId: '123456789',
  ticket: ticket,
  displayName: '书房电脑',
  startedAt: DateTime.fromMillisecondsSinceEpoch(_start - 75000),
  elapsed: const Duration(seconds: 75),
  canDisconnect: true,
  dataOnly: files,
  watchOnly: watch,
  displayDeviceId: display,
);

FarlinkAppState state({
  List<RemoteSessionState> outgoing = const [],
  List<IncomingSession> incoming = const [],
  String platform = 'unknown',
  String account = 'alice',
  String host = 'one.example',
  int port = 4100,
  String signal = 'signal.example',
  bool locked = false,
  String? active = '123456789',
  String? files,
  bool dark = false,
}) => FarlinkAppState(
  activeSessionId: active,
  fileTransferRemoteId: files,
  fileTransferLastLocalPath: '/private/files',
  themeMode: dark ? FarlinkThemeMode.dark : FarlinkThemeMode.light,
  snapshot: CoreSnapshot(
    coreLoaded: true,
    sessions: outgoing,
    incomingSessions: incoming,
    appLock: locked ? _lock : null,
    local: LocalDeviceState(
      platform: platform,
      serverHost: signal,
      password: 'do-not-record',
      lanAddress: '192.0.2.55',
    ),
    account: AccountState(
      signedIn: account.isNotEmpty,
      username: account,
      serverHost: host,
      serverPort: port,
    ),
  ),
);

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  late ConnectionHistoryRecorder recorder;
  late int now;
  final events = <MethodCall>[];
  Map getArgs() => events.last.arguments as Map;
  List live() => getArgs()['live'] as List;
  List ended() => getArgs()['ended'] as List;

  setUp(() {
    events.clear();
    now = _start;
    messenger.setMockMethodCallHandler(_channel, (call) async {
      events.add(call);
      return true;
    });
    recorder = ConnectionHistoryRecorder(
      channel: _channel,
      preview: false,
      clock: () => DateTime.fromMillisecondsSinceEpoch(now),
    );
  });
  tearDown(() {
    recorder.dispose();
    messenger.setMockMethodCallHandler(_channel, null);
  });

  test(
    'only established connections, both directions, one end per connection',
    () async {
      expect(await recorder.show(), isFalse);
      recorder.observe(
        state(
          outgoing: [
            outbound(status: 'connecting'),
            outbound(status: 'failed'),
          ],
        ),
      );
      expect(events, isEmpty);
      recorder.observe(
        state(outgoing: [outbound()], incoming: [inbound(files: true)]),
      );
      expect(live(), hasLength(2));
      expect(live().first['incoming'], isFalse);
      expect(live().first['start'], _start - 16000);
      expect(live().first['kind'], 'control');
      expect(live().last['incoming'], isTrue);
      expect(live().last['start'], _start - 75000);
      expect(live().last['kind'], 'files');
      now += 5000;
      recorder.observe(
        state(
          outgoing: [outbound(elapsed: 21)],
          incoming: [inbound(files: true)],
        ),
      );
      expect(events, hasLength(1));
      recorder.observe(state(outgoing: [outbound(status: 'disconnected')]));
      expect(live(), isEmpty);
      expect(ended(), hasLength(2));
      expect(getArgs()['now'] - ended().first['start'], 21000);
      recorder.observe(state());
      expect(events, hasLength(2));
    },
  );

  test(
    'replacement tickets and bindings produce new sessions without an empty frame',
    () {
      recorder.observe(state(outgoing: [outbound()], incoming: [inbound()]));
      now += 10000;
      recorder.observe(
        state(
          outgoing: [outbound(binding: 92, elapsed: 0)],
          incoming: [inbound(ticket: 124)],
        ),
      );
      expect(live().first['start'], now);
      expect(ended(), hasLength(2));
      expect(live(), hasLength(2));
      final json = jsonEncode(getArgs());
      for (final private in [
        'do-not-record',
        '192.0.2.55',
        '/private/files',
        'ticket',
        'binding',
        'connectionDetail',
      ]) {
        expect(json, isNot(contains(private)));
      }
    },
  );

  test('macOS keeps watch-only metadata on live and ended rows', () {
    recorder.observe(state(incoming: [inbound(watch: true)]));
    expect(live().single, containsPair('kind', 'control'));
    expect(live().single, containsPair('watchOnly', true));
    recorder.observe(state());
    expect(ended().single, containsPair('watchOnly', true));
    recorder.observe(state(incoming: [inbound(ticket: 124)]));
    expect(live().single.containsKey('watchOnly'), isFalse);
  });

  test(
    'standalone file window, closing transition and shared control connection',
    () {
      recorder.observe(
        state(outgoing: [outbound()], active: null, files: '123456789'),
      );
      expect(live().single['kind'], 'files');
      recorder.observe(state(outgoing: [outbound()], active: null));
      recorder.observe(state());
      expect(ended().single['kind'], 'files');
      recorder.observe(state(outgoing: [outbound()], files: '123456789'));
      expect(live().single['kind'], 'control');
      recorder.observe(
        state(outgoing: [outbound(peer: 'other')], active: null),
      );
      expect(live().single['kind'], 'tool');
    },
  );

  test(
    'LAN transport keys and address fallbacks stay out of display and storage',
    () {
      recorder.observe(
        state(
          outgoing: [
            outbound(
              peer: 'lan/secret',
              name: '192.0.2.55:52888',
              lanId: '123 456 789',
            ),
            outbound(peer: '[2001:db8::1]:52888', name: '2001:db8::1'),
          ],
        ),
      );
      expect(live().first['id'], '123456789');
      expect(live().last['id'], '');
      final json = jsonEncode(live());
      for (final text in ['secret', '192.0.2.55', '2001:db8']) {
        expect(json, isNot(contains(text)));
      }
    },
  );

  test(
    'lock hides immediately, rejects show, ignores redacted rows and resumes once',
    () async {
      recorder.observe(state(outgoing: [outbound()]));
      expect(await recorder.show(), isTrue);
      recorder.observe(state(locked: true, incoming: [inbound()]));
      expect(events.last.method, 'hide');
      final count = events.length;
      expect(await recorder.show(), isFalse);
      recorder.observe(state(locked: true));
      expect(events.length, count);
      now += 12000;
      recorder.observe(state(outgoing: [outbound(elapsed: 28)]));
      expect(ended(), isEmpty);
      expect(live().single['start'], _start - 16000);
      expect(events.last.method, 'update');
    },
  );

  test(
    'account and both endpoints partition records, old connections cannot follow a switch',
    () async {
      recorder.observe(state(outgoing: [outbound()]));
      final original = getArgs()['scope'];
      recorder.observe(state(account: 'bob', outgoing: [outbound()]));
      expect(events.last.method, 'hide');
      expect((events[events.length - 2].arguments as Map)['scope'], original);
      expect(await recorder.show(), isTrue);
      expect(live(), isEmpty);
      final scopes = {original, getArgs()['scope']};
      for (final next in [
        state(host: 'two.example'),
        state(port: 4200),
        state(signal: 'other'),
        state(account: ''),
      ]) {
        recorder.observe(next);
        await recorder.show();
        scopes.add(getArgs()['scope']);
      }
      expect(scopes, hasLength(6));
      recorder.observe(state(host: 'ONE.example', outgoing: [outbound()]));
      expect(getArgs()['scope'], original);
      expect(live(), hasLength(1));
    },
  );

  test(
    'theme changes update an open window without recording another connection',
    () async {
      recorder.observe(state());
      await recorder.show();
      recorder.observe(state(dark: true));
      expect(events.last.method, 'update');
      expect(getArgs()['theme'], 'dark');
      expect(ended(), isEmpty);
    },
  );

  test('connections missing on unlock finish at their last observation', () {
    recorder.observe(state(incoming: [inbound()]));
    now += 5000;
    recorder.observe(state(locked: true));
    now += 3600000;
    recorder.observe(state());
    expect(ended(), hasLength(1));
    expect(getArgs()['endedAt'], _start + 5000);
    expect(getArgs()['now'], now);
  });

  testWidgets(
    'root listener detects a preview controller without reading preferences',
    (tester) async {
      final controller = FarlinkController(
        autoStartCore: false,
        persistLocalUiPrefs: false,
      );
      final container = ProviderContainer(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
      );
      addTearDown(container.dispose);
      await tester.pumpWidget(
        UncontrolledProviderScope(
          container: container,
          child: Consumer(
            builder: (context, ref, _) {
              ConnectionHistory.attach(ref);
              return const SizedBox.shrink();
            },
          ),
        ),
      );
      addTearDown(ConnectionHistory.dispose);
      expect(await ConnectionHistory.show(), isFalse);
      // ignore: invalid_use_of_protected_member, invalid_use_of_visible_for_testing_member
      controller.state = state(incoming: [inbound()]);
      expect(await ConnectionHistory.show(), isTrue);
      expect(getArgs()['preview'], isTrue);
      expect(live(), hasLength(1));
      await tester.pump(const Duration(minutes: 1));
      expect(events.last.method, 'update');
      ConnectionHistory.dispose();
      expect(events.last.method, 'hide');
      expect(await ConnectionHistory.show(), isFalse);
    },
    skip: !Platform.isMacOS,
  );

  group('local projection', () {
    late ConnectionHistoryRecorder local;
    setUp(() {
      local = ConnectionHistoryRecorder(
        channel: _channel,
        preview: true,
        useLocalStore: true,
        clock: () => DateTime.fromMillisecondsSinceEpoch(now),
      );
    });
    tearDown(() => local.dispose());

    for (final platform in ['android', 'ios']) {
      test(
        '$platform active override, watch, shared control, reconnect and wireless display',
        () async {
          final session = outbound();
          final mobile = state(platform: platform);
          local.observe(
            mobile.copyWith(
              sessionOverrides: {
                session.remoteId: session.copyWith(status: 'connecting'),
              },
            ),
          );
          expect(await local.show(), isTrue);
          expect(local.store!.rows, isEmpty);
          final viewing = mobile.copyWith(
            sessionOverrides: {
              session.remoteId: session.copyWith(watchOnly: true),
            },
          );
          local.observe(viewing);
          local.observe(viewing);
          await local.show();
          expect(local.store!.rows.single.kind, 'watch');
          now += 2000;
          final shared = state(
            platform: platform,
            outgoing: [session],
            files: session.remoteId,
          ).copyWith(sessionOverrides: {session.remoteId: session});
          local.observe(shared);
          await local.show();
          expect(local.store!.rows.single.kind, 'control');
          expect(local.store!.rows.single.start, _start - 16000);
          local.observe(mobile);
          final display = mobile.copyWith(
            sessionOverrides: {session.remoteId: session},
          );
          local.observe(display.copyWith(preparingDisplay: true));
          local.observe(display);
          await local.show();
          expect(local.store!.rows.map((e) => e.kind), ['display', 'control']);
          expect(local.store!.rows.last.end, now);
          expect(events, isEmpty);
        },
      );
    }

    test(
      'Android host ignores prompts, transitions in-place and never stores own ID or LAN label',
      () async {
        final mobile = state(platform: 'android', active: null);
        local.observe(mobile);
        void report(String phase, {String peer = 'C-123456789'}) {
          local.observeAndroidHost(mobile, {
            'phase': phase,
            'enabled': phase != 'off',
            'peer': peer,
            'deviceId': '999999999',
            'lanEndpoint': '192.0.2.11:2334',
            'credential': 'top-secret',
          });
        }

        for (final phase in ['off', 'waiting', 'prompt', 'authorizing']) {
          report(phase);
        }
        await local.show();
        expect(local.store!.rows, isEmpty);
        report('controlling');
        now += 4500;
        report('viewing');
        report('viewing');
        await local.show();
        final row = local.store!.rows.single;
        expect(row.id, '123456789');
        expect(row.incoming, isTrue);
        expect(row.kind, 'watch');
        expect(row.start, _start);
        report('off');
        report('controlling', peer: 'office (192.0.2.99:1234)');
        await local.show();
        expect(local.store!.rows.first.id, isEmpty);
        expect(local.store!.rows.last.end, now);
        final wire = jsonEncode(
          local.store!.rows.map((e) => e.toJson()).toList(),
        );
        for (final text in ['999999999', '192.0.2', 'top-secret']) {
          expect(wire, isNot(contains(text)));
        }
      },
    );

    test(
      'Android separate file link closes once and a previous close cannot end its successor',
      () async {
        final mobile = state(platform: 'android', active: null);
        const device = DeviceEntry(
          id: 'lan/random',
          displayName: '目录 10.99.3.2',
          lanDeviceId: '234 567 890',
        );
        local.observe(mobile);
        final first = local.startFiles(mobile, device);
        now += 500;
        local.endFiles(mobile, first);
        final last = local.startFiles(mobile, device);
        local.endFiles(mobile, first);
        await local.show();
        expect(local.store!.rows, hasLength(2));
        expect(local.store!.rows.first.kind, 'files');
        expect(local.store!.rows.first.id, '234567890');
        expect(local.store!.rows.first.name, '远程设备');
        expect(local.store!.rows.first.end, isNull);
        local.endFiles(mobile, last);
        local.endFiles(mobile, last);
        await local.show();
        expect(local.store!.rows.where((e) => e.end != null), hasLength(2));
      },
    );

    test(
      'Linux file intent survives consumption and desktop overrides cannot revive ended sessions',
      () async {
        final session = outbound();
        final connected = state(platform: 'linux', outgoing: [session]);
        local.observe(connected, tool: SessionToolIntent.files);
        local.observe(connected);
        local.observe(
          state(
            platform: 'linux',
          ).copyWith(sessionOverrides: {session.remoteId: session}),
        );
        await local.show();
        expect(local.store!.rows.single.kind, 'files');
        expect(local.store!.rows.single.end, now);
      },
    );

    test(
      'inbound watches, files, display, unsafe labels and ownership after lock',
      () async {
        final snapshot = state(
          platform: 'windows',
          incoming: [
            inbound(watch: true),
            inbound(ticket: 124, files: true),
            inbound(ticket: 125, display: '123456789'),
          ],
          outgoing: [
            outbound(name: 'desk (10.4.3.2)'),
            outbound(peer: 'other', name: 'pc do-not-record'),
            outbound(peer: 'do-not-record', name: '密码=secret'),
          ],
        );
        local.observe(snapshot);
        await local.show();
        final first = local.store!;
        expect(
          first.rows.where((e) => e.incoming).map((e) => e.kind),
          unorderedEquals(['watch', 'files', 'display']),
        );
        final wire = jsonEncode(first.rows.map((e) => e.toJson()).toList());
        for (final text in ['10.4.3.2', 'do-not-record', 'secret']) {
          expect(wire, isNot(contains(text)));
        }
        now += 3000;
        local.observe(state(locked: true));
        expect(await local.show(), isFalse);
        now += 60000;
        local.observe(
          state(
            account: 'bob',
            outgoing: snapshot.snapshot.sessions,
            incoming: snapshot.snapshot.incomingSessions,
          ),
        );
        await local.show();
        expect(local.store!.rows, isEmpty);
        expect(first.rows.every((e) => e.end == _start + 3000), isTrue);
      },
    );
  });
}

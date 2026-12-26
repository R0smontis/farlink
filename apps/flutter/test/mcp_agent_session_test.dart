import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:farlink_app/core/mcp/agent_session.dart';
import 'package:farlink_app/core/mcp/pairing.dart';
import 'package:flutter_test/flutter_test.dart';

typedef _Json = Map<String, dynamic>;

// Use the real stdio transport and the desktop's pairing implementation, but
// only with fixture pixels and input sinks. Never discover the user's sessions.
class _Fixture {
  late Directory temp;
  late Process host;
  late StreamIterator<String> responses;
  int sequence = 0;
  int media = 1;
  int width = 1920;
  bool permitted = true;
  bool approve = false;
  int resets = 0;
  final events = <String>[];
  final reviews = <String>[];
  Completer<void>? capturing;
  Completer<void>? captureGate;
  Completer<void>? startedDrag;

  AgentTarget get target => (
    binding: (
      remote: 'unit',
      media: media,
      texture: 7,
      displayBinding: 23,
      display: 1,
      displayKey: 'screen',
    ),
    name: '测试窗口',
    width: width,
    height: 1080,
    keyboard: permitted,
    mouse: permitted,
  );

  late final agent = AgentSession(
    target: () => target,
    capture: (binding, w, h) async {
      capturing?.complete();
      await captureGate?.future;
      return (
        width: 320,
        height: 180,
        bytes: Uint8List.fromList([255, 216, 255, 217]),
      );
    },
    mouse: (flag, x, y, delta) {
      events.add('mouse $flag $x $y');
      if (flag == 1) startedDrag?.complete();
    },
    key: (code, down) => events.add('key $code $down'),
    typeText: (binding, text) {
      events.add('text $text');
      return true;
    },
    releaseInput: () => resets++,
    confirmTerminal: (command) async {
      reviews.add(command);
      return approve;
    },
  );

  Future<void> start() async {
    temp = await Directory.systemTemp.createTemp('farlink-mcp-test-');
    host = await Process.start(
      'node',
      [File('../mcp/server.mjs').absolute.path],
      environment: {'HOME': temp.path, 'LOCALAPPDATA': temp.path},
    );
    addTearDown(() async {
      captureGate?.complete();
      agent.dispose();
      await host.stdin.close();
      await host.exitCode.timeout(
        const Duration(seconds: 3),
        onTimeout: () {
          host.kill();
          return -1;
        },
      );
      await responses.cancel();
      await temp.delete(recursive: true);
    });
    responses = StreamIterator(
      host.stdout.transform(utf8.decoder).transform(const LineSplitter()),
    );
    final init = await rpc('initialize', {
      'protocolVersion': '2025-11-25',
      'clientInfo': {'name': 'Farlink Test', 'version': '1'},
      'capabilities': {},
    });
    expect(init['protocolVersion'], '2025-11-25');
    host.stdin.writeln(
      jsonEncode({'jsonrpc': '2.0', 'method': 'notifications/initialized'}),
    );
  }

  Future<_Json> rpc(String method, _Json params) async {
    host.stdin.writeln(
      jsonEncode({
        'jsonrpc': '2.0',
        'id': ++sequence,
        'method': method,
        'params': params,
      }),
    );
    expect(
      await responses.moveNext().timeout(const Duration(seconds: 5)),
      isTrue,
    );
    final response = jsonDecode(responses.current) as _Json;
    expect(response['id'], sequence);
    expect(response['error'], isNull);
    return response['result'] as _Json;
  }

  Future<_Json> call(String name, [_Json args = const {}]) async {
    final response = await rpc('tools/call', {
      'name': 'farlink_$name',
      'arguments': args,
    });
    final content = response['content'] as List;
    final result = jsonDecode(content.first['text'] as String) as _Json;
    if (result.containsKey('frame_id')) {
      expect(content.last['mimeType'], 'image/jpeg');
      expect(base64Decode(content.last['data'] as String), [
        255,
        216,
        255,
        217,
      ]);
    }
    return result;
  }

  Future<List<PairingRequest>> pending() => PairingRequest.pending(
    root: Directory(
      '${temp.path}/${Platform.isWindows ? 'Farlink' : '.farlink'}',
    ),
  );

  Future<void> grant(AgentPermission mode) async {
    final response = await call('request_access', {'mode': 'terminal'});
    final req = (await pending()).single;
    expect(req.code, response['code']);
    expect(req.client, 'Farlink Test');
    expect(
      await agent.pair(req, target.binding, mode, const Duration(minutes: 5)),
      isTrue,
    );
    expect((await call('status'))['mode'], mode.name);
    expect(await pending(), isEmpty);
  }

  _Json click(_Json frame, String operation) => {
    'operation_id': operation,
    'frame_id': frame['frame_id'],
    'type': 'click',
    'x': 319,
    'y': 179,
    'wait_ms': 0,
  };
}

bool hasNode() {
  try {
    final version = Process.runSync('node', ['--version']).stdout as String;
    return int.parse(version.split('.').first.substring(1)) >= 22;
  } on ProcessException {
    return false;
  }
}

void main() {
  test(
    'pairing input handles split Unicode, line framing and length bounds',
    () async {
      final bytes = utf8.encode('{"x":"测"}\n{"y":2}\n');
      expect(
        await agentMessages(
          Stream.fromIterable(bytes.map((x) => [x])),
        ).toList(),
        [
          {'x': '测'},
          {'y': 2},
        ],
      );
      await expectLater(
        agentMessages(Stream.value(List.filled(65537, 32))),
        emitsError(isA<FormatException>()),
      );
    },
  );
  group(
    'Dart desktop + Node stdio',
    () {
      late _Fixture f;
      setUp(() async {
        f = _Fixture();
        await f.start();
      });
      test('requires authorization and allows a view-only downgrade', () async {
        expect((await f.call('screenshot'))['error'], 'not_authorized');
        await f.grant(AgentPermission.view);
        final frame = await f.call('screenshot');
        expect(frame['source_width'], 1920);
        expect(
          (await f.call('action', f.click(frame, 'view-0001')))['error'],
          'permission_denied',
        );
        expect(f.events, isEmpty);
        expect((await f.call('release'))['state'], 'idle');
      });
      test(
        'prevents escalation, excessive duration and wrong session',
        () async {
          await f.call('request_access');
          final request = (await f.pending()).single;
          final initial = f.target.binding;
          expect(
            await f.agent.pair(
              request,
              initial,
              AgentPermission.control,
              const Duration(minutes: 1),
            ),
            isFalse,
          );
          expect(
            await f.agent.pair(
              request,
              initial,
              AgentPermission.view,
              const Duration(minutes: 31),
            ),
            isFalse,
          );
          f.media++;
          expect(
            await f.agent.pair(
              request,
              initial,
              AgentPermission.view,
              const Duration(minutes: 1),
            ),
            isFalse,
          );
          expect(f.agent.paired, isFalse);
          expect((await f.call('status'))['state'], 'pending');
        },
      );
      test(
        'latest screenshot mapping, duplicate, pause, resize and disconnect',
        () async {
          await f.grant(AgentPermission.control);
          final frame = await f.call('screenshot');
          final first = f.click(frame, 'click-0001');
          final next = await f.call('action', first);
          expect(next['submitted'], isTrue);
          expect(f.events, [
            'mouse 0 1.0 1.0',
            'mouse 1 1.0 1.0',
            'mouse 2 1.0 1.0',
          ]);
          expect(
            (await f.call('action', first))['error'],
            'duplicate_operation',
          );
          expect(
            (await f.call('action', f.click(frame, 'click-0002')))['error'],
            'stale_frame',
          );
          f.agent.pause();
          expect((await f.call('screenshot'))['error'], 'paused');
          f.agent.resume();
          expect(
            (await f.call('action', f.click(next, 'click-0003')))['error'],
            'stale_frame',
          );
          final current = await f.call('screenshot');
          f.width = 1600;
          expect(
            (await f.call('action', f.click(current, 'click-0004')))['error'],
            'stale_frame',
          );
          expect(f.events, hasLength(3));
          f.media++;
          f.agent.recheck();
          expect(f.agent.paired, isFalse);
        },
      );
      test(
        'requires local confirmation before text and Enter, including after rejection',
        () async {
          await f.grant(AgentPermission.terminal);
          Future<_Json> submit(String operation) async => f.call('terminal', {
            'command': 'echo Hello',
            'operation_id': operation,
            'frame_id': (await f.call('screenshot'))['frame_id'],
            'wait_ms': 0,
          });
          expect((await submit('command-1'))['error'], 'command_declined');
          expect(f.events, isEmpty);
          f.approve = true;
          expect((await submit('command-2'))['submitted'], isTrue);
          expect(f.reviews, ['echo Hello', 'echo Hello']);
          expect(f.events, ['text echo Hello', 'key 13 true', 'key 13 false']);
        },
      );
      test(
        'does not return pixels if the binding changes during capture',
        () async {
          await f.grant(AgentPermission.view);
          f.capturing = Completer<void>();
          f.captureGate = Completer<void>();
          final result = f.call('screenshot');
          await f.capturing!.future.timeout(const Duration(seconds: 3));
          f.media++;
          f.captureGate!.complete();
          f.captureGate = null;
          expect((await result)['error'], 'disconnected');
          expect(f.agent.paired, isFalse);
        },
      );
      test('releases the button if local input interrupts a drag', () async {
        await f.grant(AgentPermission.control);
        final frame = await f.call('screenshot');
        f.startedDrag = Completer<void>();
        final action = f.call('action', {
          ...f.click(frame, 'drag-0001'),
          'type': 'drag',
          'to_x': 0,
          'to_y': 0,
        });
        await f.startedDrag!.future.timeout(const Duration(seconds: 3));
        f.agent.pause();
        expect((await action)['error'], 'access_revoked');
        expect(f.resets, 1);
        expect(f.events, hasLength(2));
      });
    },
    skip: hasNode()
        ? false
        : 'Requires Node.js 22+ for the stdio integration tests.',
  );
}

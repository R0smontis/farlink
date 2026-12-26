import 'package:farlink_app/core/mcp/desktop_action.dart';
import 'package:flutter_test/flutter_test.dart';

DesktopAction _parse(Map<String, dynamic> args) =>
    DesktopAction.parse(args, width: 101, height: 51);

final _invalid = throwsA(
  isA<FormatException>().having(
    (e) => e.message,
    'message',
    'invalid_arguments',
  ),
);

Matcher _stateError(String message) =>
    throwsA(isA<StateError>().having((e) => e.message, 'message', message));

class _Inputs {
  final mouse = <(int, double, double, double)>[];
  final keys = <(int, bool)>[];
  final texts = <String>[];
  bool acceptText = true;
  bool Function() allowed = () => true;
  void Function()? afterEvent;

  Future<void> run(DesktopAction action) => action.dispatch(
    allowed: allowed,
    mouse: (flag, x, y, wheel) {
      mouse.add((flag, x, y, wheel));
      afterEvent?.call();
    },
    key: (vk, down) {
      keys.add((vk, down));
      afterEvent?.call();
    },
    typeText: (text) {
      texts.add(text);
      return acceptText;
    },
  );
}

void main() {
  const point = {'x': 25, 'y': 50};
  const move = {'type': 'move', ...point};
  const drag = {'type': 'drag', ...point, 'to_x': 100, 'to_y': 0};
  const chord = {
    'type': 'key',
    'keys': ['CTRL', 'A'],
  };

  test('only the fields for the selected action are accepted', () {
    for (final args in <Map<String, dynamic>>[
      {},
      {'type': 1},
      {'type': 'mouse_down', ...point},
      {
        'type': 'key_up',
        'keys': ['A'],
      },
      {...move, 'unknown': null},
      {...move, 'button': 'left'},
      {'type': 'click', ...point, 'button': null},
      {'type': 'click', ...point, 'button': 'back'},
      {'type': 'double_click', ...point, 'to_x': 1},
      {...drag, 'delta': 1},
      {'type': 'scroll', ...point, 'delta': 1, 'button': 'left'},
      {...chord, 'x': 0},
      {...chord, 'down': true},
      {...chord, 'hold_ms': 5},
      {...chord, 'text': 'a'},
      {
        'type': 'type',
        'text': 'a',
        'keys': ['A'],
      },
    ]) {
      expect(() => _parse(args), _invalid, reason: '$args');
    }
  });

  test('all coordinates are mandatory integer pixels within this frame', () {
    for (final args in <Map<String, dynamic>>[
      move,
      {'type': 'click', ...point},
      {'type': 'double_click', ...point},
      drag,
      {'type': 'scroll', ...point, 'delta': 1},
    ]) {
      for (final field in ['x', 'y', 'to_x', 'to_y']) {
        if (!args.containsKey(field)) continue;
        expect(() => _parse({...args}..remove(field)), _invalid);
        final extent = field.endsWith('x') ? 101 : 51;
        for (final bad in [null, -1, extent, 1.0, '1', true]) {
          expect(() => _parse({...args, field: bad}), _invalid);
        }
      }
    }
    for (final args in [move, chord]) {
      expect(() => DesktopAction.parse(args, width: 0, height: 51), _invalid);
      expect(() => DesktopAction.parse(args, width: 101, height: -1), _invalid);
    }
  });

  test('IDs are external and wait_ms is metadata only', () async {
    expect(_parse(move).waitMs, 220);
    expect(_parse({...move, 'wait_ms': 0}).waitMs, 0);
    for (final bad in [null, -1, 2001, 220.0, '220', false]) {
      expect(() => _parse({...move, 'wait_ms': bad}), _invalid);
    }
    final action = _parse({
      ...move,
      'frame_id': 'frame',
      'operation_id': 'operation',
      'wait_ms': 2000,
    });
    expect(action.type, 'move');
    expect(action.needsMouse, isTrue);
    expect(action.waitMs, 2000);
    final inputs = _Inputs();
    var done = false;
    final dispatch = inputs.run(action).then((_) => done = true);
    await Future<void>.delayed(Duration.zero);
    expect(done, isTrue);
    await dispatch;
    expect(inputs.mouse, [(0, 0.25, 1.0, 0.0)]);
  });

  test('single-pixel axes stay finite', () async {
    final inputs = _Inputs();
    await inputs.run(
      DesktopAction.parse(
        {'type': 'move', 'x': 0, 'y': 0},
        width: 1,
        height: 1,
      ),
    );
    expect(inputs.mouse, [(0, 0.0, 0.0, 0.0)]);
  });

  test('clicks move first and pair each button at the same point', () async {
    for (final (button, down) in [
      (null, 1),
      ('left', 1),
      ('right', 3),
      ('middle', 5),
    ]) {
      final inputs = _Inputs();
      await inputs.run(
        _parse({
          'type': 'click',
          ...point,
          if (button != null) 'button': button,
        }),
      );
      expect(inputs.mouse, [
        (0, 0.25, 1.0, 0.0),
        (down, 0.25, 1.0, 0.0),
        (down + 1, 0.25, 1.0, 0.0),
      ]);
    }
    final inputs = _Inputs();
    await inputs.run(_parse({'type': 'double_click', ...point}));
    expect(inputs.mouse.map((e) => e.$1), [0, 1, 2, 1, 2]);
  });

  test(
    'drag interpolates a bounded path and releases at the endpoint',
    () async {
      final inputs = _Inputs();
      await inputs.run(_parse({...drag, 'button': 'right'}));
      final events = inputs.mouse;
      expect(events.length, inInclusiveRange(5, 20));
      expect(events[0], (0, 0.25, 1.0, 0.0));
      expect(events[1], (3, 0.25, 1.0, 0.0));
      for (var i = 2; i < events.length - 1; i++) {
        final (flag, x, y, wheel) = events[i];
        expect(flag, 0);
        expect(wheel, 0);
        expect(x, greaterThan(events[i - 1].$2));
        expect(y, lessThan(events[i - 1].$3));
        expect(x, closeTo(1 - 0.75 * y, 1e-10));
      }
      expect(events[events.length - 2], (0, 1.0, 0.0, 0.0));
      expect(events.last, (4, 1.0, 0.0, 0.0));
    },
  );

  test('vertical scroll uses signed 60-pixel notches', () async {
    const scroll = {'type': 'scroll', ...point};
    expect(() => _parse(scroll), _invalid);
    for (final bad in [null, 0, -13, 13, 1.0, '1']) {
      expect(() => _parse({...scroll, 'delta': bad}), _invalid);
    }
    for (final delta in [-12, -1, 1, 12]) {
      final inputs = _Inputs();
      await inputs.run(_parse({...scroll, 'delta': delta}));
      expect(inputs.mouse, [(0, 0.25, 1.0, 0.0), (7, 0.25, 1.0, delta * 60.0)]);
    }
  });

  test('rejects malformed, oversized or duplicate VK chords', () {
    expect(() => _parse({'type': 'key'}), _invalid);
    for (final keys in [
      null,
      'CTRL+A',
      [],
      [''],
      [65],
      ['A', null],
      ['A', 'a'],
      ['Ctrl', 'CONTROL'],
      ['Win', 'Command'],
      ['F0'],
      ['F25'],
      ['F01'],
      ['CTRL_DOWN'],
      ['A', 'B', 'C', 'D', 'E', 'F'],
    ]) {
      expect(() => _parse({'type': 'key', 'keys': keys}), _invalid);
    }
  });

  test('chords snapshot VKs and release in reverse order', () async {
    final names = ['Ctrl', 'alt', 'SHIFT', 'Meta', 'a'];
    final action = _parse({'type': 'key', 'keys': names});
    names.clear();
    expect(action.needsMouse, isFalse);
    final inputs = _Inputs();
    await inputs.run(action);
    const codes = [0x11, 0x12, 0x10, 0x5b, 0x41];
    expect(inputs.keys, [
      for (final code in codes) (code, true),
      for (final code in codes.reversed) (code, false),
    ]);
    expect(inputs.mouse, isEmpty);
  });

  test(
    'aliases, navigation, function keys and punctuation use Windows VKs',
    () async {
      for (final entry in const {
        'Win': 0x5b,
        'Command': 0x5b,
        'cmd': 0x5b,
        'Enter': 0x0d,
        'ArrowRight': 0x27,
        'HOME': 0x24,
        'PgDn': 0x22,
        'Del': 0x2e,
        'F1': 0x70,
        'f12': 0x7b,
        'F24': 0x87,
        '9': 0x39,
        ';': 0xba,
        '=': 0xbb,
        '-': 0xbd,
        '/': 0xbf,
        '\\': 0xdc,
        "'": 0xde,
      }.entries) {
        final inputs = _Inputs();
        await inputs.run(
          _parse({
            'type': 'key',
            'keys': [entry.key],
          }),
        );
        expect(inputs.keys, [(entry.value, true), (entry.value, false)]);
      }
    },
  );

  test(
    'text is bounded by Unicode scalar count and excludes controls',
    () async {
      expect(() => _parse({'type': 'type'}), _invalid);
      for (final bad in [
        null,
        42,
        '',
        'a\nb',
        '\t',
        '\u0000',
        '\u007f',
        '\u009f',
        '\ud800',
        'a' * 1001,
        '😀' * 1001,
      ]) {
        expect(() => _parse({'type': 'type', 'text': bad}), _invalid);
      }
      final text = '中${'😀' * 999}';
      final action = _parse({'type': 'type', 'text': text});
      expect(action.needsMouse, isFalse);
      final inputs = _Inputs();
      await inputs.run(action);
      expect(inputs.texts, [text]);
      inputs.acceptText = false;
      await expectLater(inputs.run(action), _stateError('text_failed'));
      expect(inputs.texts, [text, text]);
    },
  );

  test('denied actions emit nothing', () async {
    final inputs = _Inputs()..allowed = () => false;
    for (final args in [
      move,
      drag,
      chord,
      {'type': 'type', 'text': 'a'},
    ]) {
      await expectLater(
        inputs.run(_parse(args)),
        _stateError('access_revoked'),
      );
    }
    expect(inputs.mouse, isEmpty);
    expect(inputs.keys, isEmpty);
    expect(inputs.texts, isEmpty);
  });

  test('revocation stops every chord edge even if access returns', () async {
    for (var deniedAt = 1; deniedAt <= 4; deniedAt++) {
      var checks = 0;
      final inputs = _Inputs()..allowed = () => ++checks != deniedAt;
      await expectLater(
        inputs.run(_parse(chord)),
        _stateError('access_revoked'),
      );
      expect(inputs.keys.length, deniedAt - 1);
    }
  });

  test('revocation during a drag skips further movement and release', () async {
    final inputs = _Inputs();
    var denied = false;
    inputs.allowed = () => !denied;
    final pending = inputs.run(_parse(drag));
    denied = true;
    await expectLater(pending, _stateError('access_revoked'));
    expect(inputs.mouse.map((e) => e.$1), [0, 1]);
  });

  test(
    'callback failures still unwind pressed keys and buttons with access',
    () async {
      final inputs = _Inputs();
      final failure = Exception('input');
      inputs.afterEvent = () {
        if (inputs.keys.length == 2 || inputs.mouse.length == 3) throw failure;
      };
      await expectLater(inputs.run(_parse(chord)), throwsA(same(failure)));
      expect(inputs.keys, [(17, true), (65, true), (65, false), (17, false)]);
      await expectLater(inputs.run(_parse(drag)), throwsA(same(failure)));
      expect(inputs.mouse.map((e) => e.$1), [0, 1, 0, 2]);
      expect(inputs.mouse.last.$2, inputs.mouse[2].$2);
      expect(inputs.mouse.last.$3, inputs.mouse[2].$3);
    },
  );
}

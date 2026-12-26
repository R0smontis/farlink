typedef _Point = ({double x, double y});

/// One validated input action. The caller owns the frame and operation IDs,
/// session cleanup after revocation, and the post-action [waitMs] delay.
class DesktopAction {
  DesktopAction._(
    this.type,
    this.waitMs, {
    _Point? start,
    _Point? end,
    int button = 1,
    double wheel = 0,
    List<int> keys = const [],
    String? text,
  }) : _start = start,
       _end = end,
       _button = button,
       _wheel = wheel,
       _keys = keys,
       _text = text;

  final String type;
  final int waitMs;
  bool get needsMouse => _start != null;

  final _Point? _start;
  final _Point? _end;
  final int _button;
  final double _wheel;
  final List<int> _keys;
  final String? _text;

  static Never _invalid() => throw const FormatException('invalid_arguments');

  static DesktopAction parse(
    Map<String, dynamic> args, {
    required int width,
    required int height,
  }) {
    if (width <= 0 || height <= 0) _invalid();
    final type = args['type'];
    if (type is! String) _invalid();
    final fields = switch (type) {
      'move' => const {'x', 'y'},
      'click' || 'double_click' => const {'x', 'y', 'button'},
      'drag' => const {'x', 'y', 'to_x', 'to_y', 'button'},
      'scroll' => const {'x', 'y', 'delta'},
      'key' => const {'keys'},
      'type' => const {'text'},
      _ => _invalid(),
    };
    const common = {'frame_id', 'operation_id', 'type', 'wait_ms'};
    if (args.keys.any((k) => !common.contains(k) && !fields.contains(k))) {
      _invalid();
    }

    int integer(String name, int min, int max) {
      final value = args[name];
      if (value is! int || value < min || value > max) _invalid();
      return value;
    }

    final wait = args.containsKey('wait_ms')
        ? integer('wait_ms', 0, 2000)
        : 220;
    if (type == 'key') {
      final names = args['keys'];
      if (names is! List || names.isEmpty || names.length > 5) _invalid();
      final keys = <int>[];
      for (final name in names) {
        if (name is! String) _invalid();
        final vk = _virtualKey(name);
        if (keys.contains(vk)) _invalid();
        keys.add(vk);
      }
      return DesktopAction._(type, wait, keys: keys);
    }
    if (type == 'type') {
      final text = args['text'];
      if (text is! String || text.isEmpty || text.length > 2000) _invalid();
      var count = 0;
      for (final rune in text.runes) {
        // Count Unicode scalar values and reject C0, DEL, C1 and lone surrogates.
        if (++count > 1000 ||
            rune < 0x20 ||
            (rune >= 0x7f && rune <= 0x9f) ||
            (rune >= 0xd800 && rune <= 0xdfff)) {
          _invalid();
        }
      }
      return DesktopAction._(type, wait, text: text);
    }

    double coordinate(String name, int extent) {
      final pixel = integer(name, 0, extent - 1);
      return extent == 1 ? 0.0 : pixel / (extent - 1);
    }

    final start = (x: coordinate('x', width), y: coordinate('y', height));
    final end = type == 'drag'
        ? (x: coordinate('to_x', width), y: coordinate('to_y', height))
        : null;
    final button = switch (args.containsKey('button')
        ? args['button']
        : 'left') {
      'left' => 1,
      'right' => 3,
      'middle' => 5,
      _ => _invalid(),
    };
    final delta = type == 'scroll' ? integer('delta', -12, 12) : 0;
    if (type == 'scroll' && delta == 0) _invalid();
    // Farlink's ScrollAccumulator::kPixelsPerNotch, positive upwards.
    return DesktopAction._(
      type,
      wait,
      start: start,
      end: end,
      button: button,
      wheel: delta * 60.0,
    );
  }

  Future<void> dispatch({
    required bool Function() allowed,
    required void Function(int flag, double x, double y, double wheel) mouse,
    required void Function(int vk, bool down) key,
    required bool Function(String text) typeText,
  }) async {
    // Latch revocation so that unwinding a chord cannot release into a new
    // session, even if allowed() would return true again.
    var revoked = false;
    void checkAccess() {
      if (revoked || !allowed()) {
        revoked = true;
        throw StateError('access_revoked');
      }
    }

    void pressKey(int index) {
      final vk = _keys[index];
      checkAccess();
      try {
        key(vk, true);
        if (index + 1 < _keys.length) pressKey(index + 1);
      } finally {
        checkAccess();
        key(vk, false);
      }
    }

    if (type == 'key') {
      pressKey(0);
      return;
    }
    if (type == 'type') {
      checkAccess();
      if (!typeText(_text!)) throw StateError('text_failed');
      return;
    }

    final start = _start!;
    var position = start;
    void send(int flag, [double wheel = 0]) {
      checkAccess();
      mouse(flag, position.x, position.y, wheel);
    }

    send(0);
    if (type == 'move') return;
    if (type == 'scroll') {
      send(7, _wheel);
      return;
    }

    final clicks = type == 'double_click' ? 2 : 1;
    for (var i = 0; i < clicks; i++) {
      if (i > 0) await Future<void>.delayed(const Duration(milliseconds: 60));
      checkAccess();
      try {
        mouse(_button, position.x, position.y, 0);
        if (_end case final end?) {
          const steps = 12;
          for (var step = 1; step <= steps; step++) {
            await Future<void>.delayed(const Duration(milliseconds: 12));
            final t = step / steps;
            position = step == steps
                ? end
                : (
                    x: start.x + (end.x - start.x) * t,
                    y: start.y + (end.y - start.y) * t,
                  );
            send(0);
          }
        }
      } finally {
        send(_button + 1);
      }
    }
  }

  static int _virtualKey(String name) {
    if (name.isEmpty ||
        name.length > 12 ||
        name.codeUnits.any((c) => c > 127)) {
      _invalid();
    }
    final key = name.toUpperCase();
    if (key.length == 1) {
      final c = key.codeUnitAt(0);
      if ((c >= 0x41 && c <= 0x5a) || (c >= 0x30 && c <= 0x39)) return c;
    }
    if (key.startsWith('F')) {
      final n = int.tryParse(key.substring(1));
      if (n != null && n >= 1 && n <= 24 && key == 'F$n') return 0x6f + n;
    }
    return switch (key) {
      'BACKSPACE' => 0x08,
      'TAB' => 0x09,
      'ENTER' || 'RETURN' => 0x0d,
      'SHIFT' => 0x10,
      'CTRL' || 'CONTROL' => 0x11,
      'ALT' || 'OPTION' => 0x12,
      'PAUSE' => 0x13,
      'CAPSLOCK' => 0x14,
      'ESC' || 'ESCAPE' => 0x1b,
      'SPACE' || 'SPACEBAR' || ' ' => 0x20,
      'PAGEUP' || 'PAGE_UP' || 'PGUP' => 0x21,
      'PAGEDOWN' || 'PAGE_DOWN' || 'PGDN' => 0x22,
      'END' => 0x23,
      'HOME' => 0x24,
      'LEFT' || 'ARROWLEFT' => 0x25,
      'UP' || 'ARROWUP' => 0x26,
      'RIGHT' || 'ARROWRIGHT' => 0x27,
      'DOWN' || 'ARROWDOWN' => 0x28,
      'PRINTSCREEN' || 'PRTSC' => 0x2c,
      'INSERT' || 'INS' => 0x2d,
      'DELETE' || 'DEL' => 0x2e,
      'WIN' || 'WINDOWS' || 'META' || 'CMD' || 'COMMAND' => 0x5b,
      'MENU' || 'APPS' => 0x5d,
      'NUMLOCK' => 0x90,
      'SCROLLLOCK' => 0x91,
      ';' || 'SEMICOLON' => 0xba,
      '=' || '+' || 'EQUAL' || 'PLUS' => 0xbb,
      ',' || 'COMMA' => 0xbc,
      '-' || 'MINUS' => 0xbd,
      '.' || 'PERIOD' => 0xbe,
      '/' || 'SLASH' => 0xbf,
      '`' || 'BACKQUOTE' || 'GRAVE' => 0xc0,
      '[' || 'BRACKETLEFT' => 0xdb,
      '\\' || 'BACKSLASH' => 0xdc,
      ']' || 'BRACKETRIGHT' => 0xdd,
      "'" || 'QUOTE' => 0xde,
      _ => _invalid(),
    };
  }
}

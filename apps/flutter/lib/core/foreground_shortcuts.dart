import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

typedef ShortcutChord = ({int modifiers, int usage});

const _control = 1;
const _alt = 2;
const _shift = 4;
const _command = 8;

int keyboardUsage(PhysicalKeyboardKey key) => key.usbHidUsage - 0x00070000;

int keyboardModifier(PhysicalKeyboardKey key) => switch (keyboardUsage(key)) {
  0xe0 || 0xe4 => _control,
  0xe1 || 0xe5 => _shift,
  0xe2 || 0xe6 => _alt,
  0xe3 || 0xe7 => _command,
  _ => 0,
};

ShortcutChord eventChord(KeyEvent event) {
  final keys = HardwareKeyboard.instance;
  return (
    modifiers:
        (keys.isControlPressed ? _control : 0) |
        (keys.isAltPressed ? _alt : 0) |
        (keys.isShiftPressed ? _shift : 0) |
        (keys.isMetaPressed ? _command : 0),
    usage: keyboardUsage(event.physicalKey),
  );
}

bool hasAltGr(TargetPlatform platform) {
  final keys = HardwareKeyboard.instance;
  return keys.isLogicalKeyPressed(LogicalKeyboardKey.altGraph) ||
      (platform == TargetPlatform.windows &&
          keys.isControlPressed &&
          keys.isPhysicalKeyPressed(PhysicalKeyboardKey.altRight));
}

bool desktopShortcutsAvailable(TargetPlatform platform) => switch (platform) {
  TargetPlatform.macOS || TargetPlatform.windows || TargetPlatform.linux => true,
  _ => false,
};

// AppKit menu equivalents and OS commands that should remain local if delivered.
// The OS can reserve other combinations without delivering them to the app.
bool keepMacShortcutLocal(ShortcutChord chord) => switch (chord) {
  (modifiers: _command, usage: 0x0b || 0x10 || 0x14 || 0x2b || 0x35 || 0x36) =>
    true, // H, M, Q, Tab, backtick, comma.
  (modifiers: 10, usage: 0x0b) => true, // Command+Option+H.
  (modifiers: 12, usage: 0x2b || 0x35) => true, // Command+Shift.
  (modifiers: 9, usage: 0x09) => true, // Native fullscreen.
  _ => false,
};

String? _keyLabel(int key) {
  if (key >= 0x04 && key <= 0x1d) return String.fromCharCode(0x41 + key - 4);
  if (key >= 0x1e && key <= 0x27) return '1234567890'[key - 0x1e];
  if (key >= 0x3a && key <= 0x45) return 'F${key - 0x39}';
  return switch (key) {
    0x28 => 'Enter',
    0x2a => 'Backspace',
    0x2b => 'Tab',
    0x2c => 'Space',
    0x2d => '-',
    0x2e => '=',
    0x2f => '[',
    0x30 => ']',
    0x31 || 0x32 => r'\',
    0x33 => ';',
    0x34 => "'",
    0x35 => '`',
    0x36 => ',',
    0x37 => '.',
    0x38 => '/',
    0x49 => 'Insert',
    0x4a => 'Home',
    0x4b => 'Page Up',
    0x4c => 'Delete',
    0x4d => 'End',
    0x4e => 'Page Down',
    0x4f => '→',
    0x50 => '←',
    0x51 => '↓',
    0x52 => '↑',
    _ => null,
  };
}

bool validShortcut(ShortcutChord chord) =>
    chord.modifiers > 0 &&
    chord.modifiers <= 15 &&
    chord.modifiers != _shift &&
    _keyLabel(chord.usage) != null;

List<String> shortcutParts(ShortcutChord chord, TargetPlatform platform) {
  final mac = platform == TargetPlatform.macOS;
  return [
    if ((chord.modifiers & _control) != 0) mac ? '⌃' : 'Ctrl',
    if ((chord.modifiers & _alt) != 0) mac ? '⌥' : 'Alt',
    if ((chord.modifiers & _shift) != 0) mac ? '⇧' : 'Shift',
    if ((chord.modifiers & _command) != 0)
      switch (platform) {
        TargetPlatform.macOS => '⌘',
        TargetPlatform.windows => 'Win',
        _ => 'Super',
      },
    if (chord.usage != 0)
      if (chord.usage == 0x28 && mac) '↵' else _keyLabel(chord.usage)!,
  ];
}

String shortcutLabel(ShortcutChord chord, TargetPlatform platform) =>
    shortcutParts(chord, platform).join(platform == TargetPlatform.macOS ? '' : '+');

enum SessionShortcut {
  fullscreen('fullscreen', '切换全屏显示', (modifiers: 3, usage: 0x28)),
  nextDisplay('next_display', '切换下一个屏幕', (modifiers: 3, usage: 0x11)),
  watch('watch', '切换观看 / 操作模式', (modifiers: 3, usage: 0x19)),
  smallWindow('small_window', '进入或退出小窗模式', (modifiers: 3, usage: 0x18)),
  toolbar('toolbar', '固定或取消固定全屏工具栏', (modifiers: 1, usage: 0x31));

  const SessionShortcut(this.id, this.label, this.defaultChord);

  final String id;
  final String label;
  final ShortcutChord defaultChord;

  bool availableOn(TargetPlatform platform) => switch (this) {
    smallWindow || toolbar =>
      platform == TargetPlatform.macOS || platform == TargetPlatform.windows,
    _ => desktopShortcutsAvailable(platform),
  };

  String? get condition => switch (this) {
    nextDisplay => '已连接且有多个显示屏',
    watch => '会话未锁定为仅观看',
    smallWindow => '仅窗口模式',
    toolbar => '仅全屏模式',
    fullscreen => null,
  };
}

class ForegroundShortcuts {
  const ForegroundShortcuts._(this._overrides, this.local);

  static const defaults = ForegroundShortcuts._({}, []);
  static const maxLocal = 16;

  final Map<SessionShortcut, ShortcutChord> _overrides;
  final List<ShortcutChord> local;

  ShortcutChord chord(SessionShortcut action) =>
      _overrides[action] ?? action.defaultChord;

  String? hint(SessionShortcut action, TargetPlatform platform) =>
      action.availableOn(platform) ? shortcutLabel(chord(action), platform) : null;

  bool inUse(ShortcutChord candidate, {SessionShortcut? except}) =>
      local.contains(candidate) || SessionShortcut.values.any(
        (action) => action != except && chord(action) == candidate,
      );

  ForegroundShortcuts bind(SessionShortcut action, ShortcutChord chord) {
    final overrides = Map<SessionShortcut, ShortcutChord>.of(_overrides);
    if (chord == action.defaultChord) {
      overrides.remove(action);
    } else {
      overrides[action] = chord;
    }
    return ForegroundShortcuts._(overrides, local);
  }

  ForegroundShortcuts addLocal(ShortcutChord chord) =>
      ForegroundShortcuts._(_overrides, List.unmodifiable([...local, chord]));

  ForegroundShortcuts removeLocal(ShortcutChord chord) => ForegroundShortcuts._(
    _overrides,
    List.unmodifiable(local.where((value) => value != chord)),
  );

  Map<String, Object> toJson() => {
    for (final entry in _overrides.entries)
      entry.key.id: [entry.value.modifiers, entry.value.usage],
    if (local.isNotEmpty)
      'local': [for (final chord in local) [chord.modifiers, chord.usage]],
  };

  static ForegroundShortcuts? fromCore(Object? value) {
    if (value is! Map) return null;
    if (value.isEmpty) return defaults;
    final overrides = <SessionShortcut, ShortcutChord>{};
    final local = <ShortcutChord>[];
    final used = <ShortcutChord>{};
    for (final action in SessionShortcut.values) {
      final hasOverride = value.containsKey(action.id);
      final chord = hasOverride ? _parseChord(value[action.id]) : action.defaultChord;
      if (chord == null || !used.add(chord)) return null;
      if (hasOverride) overrides[action] = chord;
    }
    if (value.containsKey('local')) {
      final entries = value['local'];
      if (entries is! List || entries.length > maxLocal) return null;
      for (final entry in entries) {
        final chord = _parseChord(entry);
        if (chord == null || !used.add(chord)) return null;
        local.add(chord);
      }
    }
    if (value.length != overrides.length + (value.containsKey('local') ? 1 : 0)) {
      return null;
    }
    return ForegroundShortcuts._(overrides, List.unmodifiable(local));
  }

  static ShortcutChord? _parseChord(Object? raw) {
    if (raw case [final int modifiers, final int usage]) {
      final chord = (modifiers: modifiers, usage: usage);
      if (validShortcut(chord)) return chord;
    }
    return null;
  }

  @override
  bool operator ==(Object other) =>
      other is ForegroundShortcuts &&
      mapEquals(_overrides, other._overrides) && listEquals(local, other.local);

  @override
  int get hashCode => Object.hash(
    Object.hashAll(SessionShortcut.values.map(chord)),
    Object.hashAll(local),
  );
}

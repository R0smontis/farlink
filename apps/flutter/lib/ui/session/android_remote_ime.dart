import 'dart:async';

import 'package:flutter/services.dart';

/// Native desktop composition for an Android editor. The local buffer only
/// contains the text we type, never any context read from the remote field.
class AndroidRemoteIme with TextInputClient {
  AndroidRemoteIme({
    required int viewId,
    required this.commit,
    required this.target,
    required Offset caret,
  }) {
    _connection = TextInput.attach(
      this,
      TextInputConfiguration(
        viewId: viewId,
        inputType: TextInputType.text,
        inputAction: TextInputAction.done,
        autocorrect: false,
        enableIMEPersonalizedLearning: false,
        smartDashesType: SmartDashesType.disabled,
        smartQuotesType: SmartQuotesType.disabled,
      ),
    );
    _connection.setEditingState(_empty);
    setCaret(caret);
    _connection.show();
  }

  final (String, int, int) target;
  final bool Function(String) commit;
  late final TextInputConnection _connection;
  static const _empty = TextEditingValue(
    selection: TextSelection.collapsed(offset: 0),
  );
  TextEditingValue _value = _empty;
  String _sent = '';
  Timer? _trim;

  bool get attached => _connection.attached;
  bool get composing =>
      _value.isComposingRangeValid && !_value.composing.isCollapsed;

  void setCaret(Offset point) {
    if (!attached) return;
    _connection.setEditableSizeAndTransform(
      const Size(1, 21),
      Matrix4.translationValues(point.dx, point.dy, 0),
    );
    const caret = Rect.fromLTWH(0, 0, 1, 21);
    _connection.setCaretRect(caret);
    _connection.setComposingRect(caret);
  }

  // Let the desktop embedder process printable keys and the IME's candidate
  // navigation. Ordinary editing/navigation keys stay on the physical wire.
  bool handles(KeyEvent event) {
    if (!attached || event is KeyUpEvent) return false;
    final keyboard = HardwareKeyboard.instance;
    if (keyboard.isControlPressed ||
        keyboard.isMetaPressed ||
        keyboard.isAltPressed) {
      return false;
    }
    final key = event.logicalKey;
    if (composing &&
        (key == LogicalKeyboardKey.backspace ||
            key == LogicalKeyboardKey.delete ||
            key == LogicalKeyboardKey.enter ||
            key == LogicalKeyboardKey.numpadEnter ||
            key == LogicalKeyboardKey.escape ||
            key == LogicalKeyboardKey.tab ||
            key == LogicalKeyboardKey.arrowUp ||
            key == LogicalKeyboardKey.arrowDown ||
            key == LogicalKeyboardKey.arrowLeft ||
            key == LogicalKeyboardKey.arrowRight ||
            key == LogicalKeyboardKey.pageUp ||
            key == LogicalKeyboardKey.pageDown)) {
      return true;
    }
    final usage = event.physicalKey.usbHidUsage - 0x70000;
    return (usage >= 4 && usage <= 0x27) ||
        (usage >= 0x2c && usage <= 0x38) ||
        (usage >= 0x54 && usage <= 0x63 && usage != 0x58) ||
        usage == 0x64 ||
        usage == 0x67 ||
        (event.character?.runes.any((r) => r >= 32 && r != 127) ?? false);
  }

  @override
  void updateEditingValue(TextEditingValue value) {
    if (!attached || value == _value) return;
    _trim?.cancel();
    _value = value;
    final fixed = composing
        ? value.text.substring(0, value.composing.start)
        : value.text;
    // A partially committed clause may leave the remaining pinyin marked.
    // Never erase remote text on a local candidate change or cancellation.
    if (fixed.startsWith(_sent)) {
      final added = fixed.substring(_sent.length);
      if (added.isNotEmpty &&
          !added.contains(RegExp(r'[\x00-\x1f\x7f-\x9f]'))) {
        var start = 0;
        while (start < added.length) {
          var end = (start + 1000).clamp(0, added.length);
          if (end < added.length && (added.codeUnitAt(end) & 0xfc00) == 0xdc00) {
            end--;
          }
          if (!commit(added.substring(start, end))) break;
          start = end;
        }
      }
      _sent = fixed;
    }
    if (!composing) {
      _trim = Timer(const Duration(milliseconds: 250), () {
        if (!attached || composing) return;
        _sent = '';
        _connection.setEditingState(_value = _empty);
      });
    }
  }

  void close() {
    _trim?.cancel();
    if (attached) _connection.close();
    _sent = '';
    _value = _empty;
  }

  @override
  void connectionClosed() {
    if (attached) _connection.connectionClosedReceived();
    _trim?.cancel();
  }

  @override
  TextEditingValue get currentTextEditingValue => _value;
  @override
  AutofillScope? get currentAutofillScope => null;
  @override
  void performAction(TextInputAction action) {}
  @override
  void performPrivateCommand(String action, Map<String, dynamic> data) {}
  @override
  void updateFloatingCursor(RawFloatingCursorPoint point) {}
  @override
  void showAutocorrectionPromptRect(int start, int end) {}
}

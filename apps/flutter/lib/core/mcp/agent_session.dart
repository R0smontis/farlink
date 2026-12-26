import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math';

import 'package:flutter/foundation.dart';

import 'desktop_action.dart';
import 'pairing.dart';

typedef AgentBinding = ({
  String remote,
  int media,
  int texture,
  int? displayBinding,
  int display,
  String? displayKey,
});
typedef AgentTarget = ({
  AgentBinding binding,
  String name,
  int width,
  int height,
  bool keyboard,
  bool mouse,
});
typedef AgentFrame = ({int width, int height, Uint8List bytes});
typedef _Json = Map<String, dynamic>;

/// One foreground remote window can grant access to one local stdio process.
/// No credentials, local screens or persistent grants cross the interface.
class AgentSession extends ChangeNotifier {
  AgentSession({
    required this.target,
    required this.capture,
    required this.mouse,
    required this.key,
    required this.typeText,
    required this.releaseInput,
    required this.confirmTerminal,
  });

  final AgentTarget? Function() target;
  final Future<AgentFrame?> Function(AgentBinding, int, int) capture;
  final void Function(int, double, double, double) mouse;
  final void Function(int, bool) key;
  final bool Function(AgentBinding, String) typeText;
  final VoidCallback releaseInput;
  final Future<bool> Function(String) confirmTerminal;

  Socket? _socket;
  AgentBinding? _binding;
  AgentPermission _mode = AgentPermission.view;
  AgentPermission get mode => _mode;
  DateTime? _deadline;
  DateTime? get deadline => _deadline;
  Timer? _watchdog;
  bool _paired = false, _paused = false, _closed = false;
  bool get paired => _paired;
  bool get paused => _paused;
  bool get pending => _binding != null && !_paired;
  int _generation = 0;
  int _interruption = 0;
  final _used = <String>{};
  final _random = Random.secure();
  ({
    String id,
    int width,
    int height,
    int sourceWidth,
    int sourceHeight,
    DateTime expires,
  })?
  _frame;
  int _maxWidth = 1440, _maxHeight = 900;
  bool _sending = false;
  String client = '';
  String lastAction = '';
  int count = 0;

  AgentTarget? _current() {
    if (_closed ||
        _binding == null ||
        _deadline == null ||
        !DateTime.now().isBefore(_deadline!)) {
      return null;
    }
    final next = target();
    if (next == null || next.binding != _binding) return null;
    if (_mode != AgentPermission.view && !next.keyboard && !next.mouse) {
      return null;
    }
    if (_mode == AgentPermission.terminal && !next.keyboard) return null;
    return next;
  }

  void recheck() {
    if (_binding != null && _current() == null) revoke();
  }

  Future<bool> pair(
    PairingRequest request,
    AgentBinding expected,
    AgentPermission granted,
    Duration duration,
  ) async {
    if (_closed ||
        _binding != null ||
        granted.index > request.mode.index ||
        duration <= Duration.zero ||
        duration > const Duration(minutes: 30)) {
      return false;
    }
    final session = target();
    if (session == null || session.binding != expected) return false;
    _mode = granted;
    _binding = expected;
    final until = DateTime.now().add(duration);
    _deadline = until;
    final generation = ++_generation;
    final handshake = Completer<bool>();
    client = request.client;
    _maxWidth = 1440;
    _maxHeight = 900;
    count = 0;
    lastAction = '';
    notifyListeners();
    void close() {
      if (!handshake.isCompleted) handshake.complete(false);
      if (_generation == generation) revoke();
    }

    try {
      if (_current() == null) {
        close();
        return false;
      }
      final socket = await request.connect(granted, session.name, until);
      if (generation != _generation || _current() == null) {
        socket.destroy();
        close();
        return false;
      }
      _socket = socket;
      bool busy = false;
      agentMessages(socket).listen(
        (message) {
          if (_generation != generation) return;
          if (!_paired) {
            if (!request.verifies(message) || _current() == null) {
              close();
              return;
            }
            _paired = true;
            _watchdog = Timer.periodic(
              const Duration(seconds: 1),
              (_) => recheck(),
            );
            handshake.complete(true);
            notifyListeners();
            return;
          }
          if (busy ||
              message['id'] is! int ||
              message['tool'] is! String ||
              message['args'] is! _Json) {
            close();
            return;
          }
          busy = true;
          unawaited(
            _answer(
              socket,
              message,
              generation,
            ).whenComplete(() => busy = false),
          );
        },
        onError: (Object _) => close(),
        onDone: close,
        cancelOnError: true,
      );
      return await handshake.future.timeout(
        const Duration(seconds: 3),
        onTimeout: () {
          close();
          return false;
        },
      );
    } catch (_) {
      close();
      return false;
    }
  }

  void pause() {
    if (!_paired || _paused) return;
    _paused = true;
    _interruption++;
    _frame = null;
    if (_sending) releaseInput();
    notifyListeners();
  }

  void resume() {
    if (!_paired || !_paused) return;
    if (_current() == null) {
      revoke();
      return;
    }
    _paused = false;
    notifyListeners();
  }

  void revoke() {
    if (_binding == null) return;
    _generation++;
    _interruption++;
    _binding = null;
    _watchdog?.cancel();
    _watchdog = null;
    _paired = false;
    _paused = false;
    _deadline = null;
    _frame = null;
    _used.clear();
    _socket?.destroy();
    _socket = null;
    if (_sending) releaseInput();
    _sending = false;
    if (!_closed) notifyListeners();
  }

  @override
  void dispose() {
    _closed = true;
    revoke();
    super.dispose();
  }

  Future<void> _answer(Socket connection, _Json request, int generation) async {
    final id = request['id'] as int;
    final interrupt = _interruption;
    bool active() =>
        generation == _generation &&
        _paired &&
        !_paused &&
        _interruption == interrupt;
    void reply(_Json payload) {
      if (generation != _generation || connection != _socket) return;
      try {
        connection.add(utf8.encode('${jsonEncode({'id': id, ...payload})}\n'));
      } on StateError {
        revoke();
      } on SocketException {
        revoke();
      }
    }

    void error(String reason) => reply({'ok': false, 'error': reason});
    try {
      if (!active()) {
        error('paused');
        return;
      }
      final peer = _current();
      if (peer == null) {
        revoke();
        return;
      }
      final args = request['args'] as _Json;
      final tool = request['tool'];
      var delay = 0;
      bool submitted = false;
      if (tool == 'farlink_screenshot') {
        if (args.keys.any((k) => k != 'max_width' && k != 'max_height')) {
          throw const FormatException();
        }
        _maxWidth = _integer(args, 'max_width', 1440, 320, 2560);
        _maxHeight = _integer(args, 'max_height', 900, 240, 1600);
      } else {
        final terminal = tool == 'farlink_terminal';
        if ((!terminal && tool != 'farlink_action') ||
            _mode == AgentPermission.view ||
            (terminal && _mode != AgentPermission.terminal)) {
          error('permission_denied');
          return;
        }
        final operation = args['operation_id'];
        if (operation is! String ||
            !RegExp(r'^[A-Za-z0-9_-]{8,64}$').hasMatch(operation)) {
          throw const FormatException();
        }
        if (_used.length >= 4096) {
          revoke();
          return;
        }
        if (!_used.add(operation)) {
          error('duplicate_operation');
          return;
        }
        final frame = _frame;
        if (frame == null ||
            frame.id != args['frame_id'] ||
            DateTime.now().isAfter(frame.expires) ||
            peer.width != frame.sourceWidth ||
            peer.height != frame.sourceHeight) {
          error('stale_frame');
          return;
        }
        final DesktopAction action;
        if (terminal) {
          if (args.keys.any(
            (k) => !const {
              'command',
              'operation_id',
              'frame_id',
              'wait_ms',
            }.contains(k),
          )) {
            throw const FormatException();
          }
          final command = args['command'];
          if (command is! String ||
              command.trim().isEmpty ||
              RegExp(
                r'[\p{Cc}\p{Cf}\p{Zl}\p{Zp}]',
                unicode: true,
              ).hasMatch(command)) {
            throw const FormatException();
          }
          action = DesktopAction.parse(
            {
              'type': 'type',
              'text': command,
              'wait_ms': args['wait_ms'] ?? 600,
            },
            width: frame.width,
            height: frame.height,
          );
          _frame = null;
          if (!await confirmTerminal(
            command,
          ).timeout(const Duration(seconds: 55), onTimeout: () => false)) {
            error('command_declined');
            return;
          }
        } else {
          action = DesktopAction.parse(
            args,
            width: frame.width,
            height: frame.height,
          );
        }
        bool allowed() {
          if (!active()) return false;
          final now = _current();
          return now != null &&
              now.width == peer.width &&
              now.height == peer.height &&
              (action.needsMouse ? now.mouse : now.keyboard);
        }

        if (!allowed()) {
          error('access_revoked');
          return;
        }
        _frame = null;
        _sending = true;
        try {
          await action.dispatch(
            allowed: allowed,
            mouse: mouse,
            key: key,
            typeText: (s) => typeText(peer.binding, s),
          );
          if (terminal) {
            await Future<void>.delayed(const Duration(milliseconds: 100));
            if (!allowed()) throw StateError('access_revoked');
            key(13, true);
            key(13, false);
          }
        } finally {
          if (generation == _generation) {
            _sending = false;
            // A gesture can lose its target between a button down and up.
            // Pause/revoke already releases any input it interrupted.
            if (active() && !allowed()) {
              releaseInput();
              recheck();
            }
          }
        }
        submitted = true;
        delay = action.waitMs;
        if (active()) {
          lastAction = terminal ? 'terminal' : action.type;
          count++;
          notifyListeners();
        }
      }
      if (delay > 0) await Future<void>.delayed(Duration(milliseconds: delay));
      if (!active()) {
        error('paused');
        return;
      }
      final before = _current();
      if (before == null) {
        revoke();
        return;
      }
      AgentFrame? image;
      try {
        image = await capture(
          before.binding,
          _maxWidth,
          _maxHeight,
        ).timeout(const Duration(seconds: 5));
      } on TimeoutException {
        image = null;
      }
      if (!active()) {
        error('paused');
        return;
      }
      final after = _current();
      if (after == null) {
        revoke();
        return;
      }
      if (image == null ||
          image.bytes.isEmpty ||
          image.bytes.length > 8 * 1024 * 1024 ||
          image.width < 1 ||
          image.width > _maxWidth ||
          image.height < 1 ||
          image.height > _maxHeight ||
          before.width != after.width ||
          before.height != after.height) {
        _frame = null;
        error(submitted ? 'submitted_capture_failed' : 'frame_unavailable');
        return;
      }
      final tag = base64Url.encode(
        List.generate(12, (_) => _random.nextInt(256)),
      );
      _frame = (
        id: tag,
        width: image.width,
        height: image.height,
        sourceWidth: after.width,
        sourceHeight: after.height,
        expires: DateTime.now().add(const Duration(seconds: 60)),
      );
      reply({
        'ok': true,
        'data': {
          'frame_id': tag,
          'width': image.width,
          'height': image.height,
          'display': after.binding.display,
          'source_width': after.width,
          'source_height': after.height,
          if (submitted) 'submitted': true,
        },
        'image': base64Encode(image.bytes),
      });
    } on FormatException {
      error('invalid_arguments');
    } on StateError catch (e) {
      error(e.message == 'access_revoked' ? 'access_revoked' : 'input_failed');
    } catch (_) {
      error('operation_failed');
    }
  }

  int _integer(_Json args, String key, int fallback, int low, int high) {
    if (!args.containsKey(key)) return fallback;
    final value = args[key];
    if (value is! int || value < low || value > high) {
      throw const FormatException();
    }
    return value;
  }
}

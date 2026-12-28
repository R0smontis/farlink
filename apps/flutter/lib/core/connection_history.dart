import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../theme/farlink_theme.dart';
import 'farlink_controller.dart';
import 'farlink_models.dart';

/// Attach once to the multi-view root, independently of the home toolbar.
abstract final class ConnectionHistory {
  static const _channel = MethodChannel('cn.farlink.app/connection-history');
  static ProviderSubscription<FarlinkAppState>? _subscription;
  static ConnectionHistoryRecorder? _recorder;

  static void attach(WidgetRef ref, {bool preview = false}) {
    if (!Platform.isMacOS) return;
    dispose();
    final controller = ref.read(farlinkControllerProvider.notifier);
    final recorder = _recorder = ConnectionHistoryRecorder(
      channel: _channel,
      preview: preview || !controller.hasLiveCore,
    );
    _channel.setMethodCallHandler((call) async {
      if (call.method != 'activity') throw MissingPluginException();
      controller.recordAppActivity();
    });
    _subscription = ref.listenManual(farlinkControllerProvider, (before, next) {
      if (before != null &&
          identical(before.snapshot, next.snapshot) &&
          before.themeMode == next.themeMode &&
          before.accentColor == next.accentColor &&
          before.activeSessionId == next.activeSessionId &&
          before.fileTransferRemoteId == next.fileTransferRemoteId &&
          before.fileTransferDeviceName == next.fileTransferDeviceName) {
        return;
      }
      recorder.observe(next);
    }, fireImmediately: true);
  }

  static Future<bool> show() async => await _recorder?.show() ?? false;

  static void dispose() {
    _subscription?.close();
    _subscription = null;
    if (_recorder == null) return;
    _channel.setMethodCallHandler(null);
    _recorder!.dispose();
    _recorder = null;
  }
}

typedef _Scope = (bool, String, String, int, bool, String, int);
typedef _Key = ({bool incoming, String peer, int? generation});
typedef _Row = ({String id, String name, String kind, int start});

_Scope _scope(CoreSnapshot s) {
  final a = s.account;
  final l = s.local;
  return (
    a.signedIn,
    a.signedIn ? a.username.trim() : '',
    a.serverHost.trim().toLowerCase(),
    a.serverPort,
    l.selfHosted,
    l.serverHost.trim().toLowerCase(),
    l.serverPort,
  );
}

final _spaces = RegExp(r'\s+');
final _stableId = RegExp(r'^[A-Za-z0-9_-]{1,128}$');
final _controls = RegExp(r'[\x00-\x1f\x7f\u202a-\u202e\u2066-\u2069]');
final _endpoint = RegExp(r'^\S+:\d+$');

// Only stable device IDs belong in history. A LAN session key is random and
// direct connection targets can contain a private address and port.
String _deviceId(String raw) {
  final id = raw.replaceAll(_spaces, '');
  return _stableId.hasMatch(id) ? id : '';
}

String _label(CoreSnapshot snapshot, String id, String name, String raw) {
  if (snapshot.account.signedIn && id.isNotEmpty) {
    for (final device in snapshot.account.devices) {
      if (device.deviceId != id) continue;
      if (device.alias.trim().isNotEmpty) {
        name = device.alias;
      } else if (isGenericPlaceholderDeviceName(name) &&
          !isGenericPlaceholderDeviceName(device.name)) {
        name = device.name;
      }
      break;
    }
  }
  if (isGenericPlaceholderDeviceName(name) && name.toLowerCase().contains('android')) {
    return 'Android 设备';
  }
  final text = name.replaceAll(_controls, '').trim();
  if (text.isEmpty ||
      text == raw ||
      text == id ||
      text.startsWith('lan/') ||
      text.contains('://') ||
      ((text.contains('.') || text.contains(':')) &&
          InternetAddress.tryParse(text) != null) ||
      _endpoint.hasMatch(text)) {
    return id.isEmpty ? '局域网设备' : '远程设备';
  }
  return String.fromCharCodes(text.runes.take(96));
}

/// Projects core snapshots to display-only rows. Tickets and media bindings
/// distinguish reconnections locally and never leave Dart.
@visibleForTesting
class ConnectionHistoryRecorder {
  ConnectionHistoryRecorder({
    required this.channel,
    required this.preview,
    DateTime Function()? clock,
  }) : _clock = clock ?? DateTime.now;

  final MethodChannel channel;
  final bool preview;
  final DateTime Function() _clock;
  _Scope? _owner;
  String _scopeKey = '';
  bool _available = false;
  bool _shown = false;
  int? _suspendedAt;
  Map<_Key, _Row> _live = {};
  final _previousOwner = <_Key>{};
  Timer? _checkpoint;
  FarlinkThemeMode? _theme;
  FarlinkAccent? _accent;

  void observe(FarlinkAppState state) {
    final s = state.snapshot;
    if (!s.coreLoaded ||
        state.appLocked ||
        (s.account.signedIn && s.account.username.trim().isEmpty)) {
      if (_available) {
        _suspendedAt = _clock().millisecondsSinceEpoch;
        _hide();
      }
      // Locked snapshots are redacted. Absence here does not mean disconnect.
      return;
    }
    final now = _clock().millisecondsSinceEpoch;
    // If a connection vanished while locked we only know it was online
    // until suspension. Do not add the entire locked interval to its duration.
    final lastSeen = _suspendedAt ?? now;
    _suspendedAt = null;
    final scope = _scope(s);
    if (scope != _owner) {
      if (_owner != null) {
        _previousOwner.addAll(_live.keys);
        _finish(lastSeen);
        _hide();
      }
      _owner = scope;
      _scopeKey = jsonEncode([
        scope.$1,
        scope.$2,
        scope.$3,
        scope.$4,
        scope.$5,
        scope.$6,
        scope.$7,
      ]);
    }
    final resumed = !_available;
    _available = true;
    final restyle = _theme != state.themeMode || _accent != state.accentColor;
    _theme = state.themeMode;
    _accent = state.accentColor;

    final next = <_Key, _Row>{};
    final carried = <_Key>{};
    bool belongsHere(_Key key) {
      if (!_previousOwner.contains(key)) return true;
      carried.add(key);
      return false;
    }

    for (final row in s.sessions) {
      if (!row.isConnected ||
          row.remoteId.isEmpty ||
          row.hostDisconnected ||
          row.credentialRejected) {
        continue;
      }
      final peer = row.remoteId;
      final key = (incoming: false, peer: peer, generation: row.media.binding);
      if (!belongsHere(key)) continue;
      final old = _live[key];
      final control = state.activeSessionId == peer;
      final files = state.fileTransferRemoteId == peer;
      // A file window may share a control connection. Closing a window can
      // also precede the native disconnect by one or more snapshots.
      final kind = control
          ? 'control'
          : files
          ? 'files'
          : old?.kind ?? 'tool';
      final id = _deviceId(row.lanDeviceId.isEmpty ? peer : row.lanDeviceId);
      final fileName = files && !control ? state.fileTransferDeviceName : null;
      final label = _label(s, id, fileName ?? row.displayName, peer);
      final elapsed = (row.elapsedSeconds ?? 0).clamp(0, now ~/ 1000);
      next[key] = (
        id: id,
        name: !control && !files && old != null ? old.name : label,
        kind: kind,
        start: old?.start ?? now - elapsed * 1000,
      );
    }
    for (final row in s.incomingSessions) {
      if (row.remoteId.isEmpty || row.ticket <= 0) continue;
      final key = (incoming: true, peer: row.remoteId, generation: row.ticket);
      if (!belongsHere(key)) continue;
      final id = _deviceId(row.deviceId);
      next[key] = (
        id: id,
        name: _label(s, id, row.displayName, row.remoteId),
        kind: row.displayDeviceId.isNotEmpty
            ? 'display'
            : row.dataOnly
            ? 'files'
            : 'control',
        start: row.startedAt.millisecondsSinceEpoch.clamp(0, now),
      );
    }
    _previousOwner.retainAll(carried);
    if (mapEquals(next, _live) && !resumed) {
      if (restyle && _shown) unawaited(_send('update', now));
      return;
    }
    final ended = Map.of(_live)..removeWhere((key, _) => next.containsKey(key));
    _live = next;
    if (_live.isEmpty) {
      _stopTimer();
    } else {
      // Bound loss on abrupt termination without writing on every core tick.
      _checkpoint ??= Timer.periodic(const Duration(minutes: 1), (_) {
        unawaited(_send('update', _clock().millisecondsSinceEpoch));
      });
    }
    if (_live.isNotEmpty || ended.isNotEmpty || _shown) {
      unawaited(_send('update', now, ended, lastSeen));
    }
  }

  Future<bool> show() async {
    if (!_available) return false;
    _shown = true;
    return _send('show', _clock().millisecondsSinceEpoch);
  }

  void _finish(int now) {
    if (_live.isEmpty) return;
    final ended = _live;
    _live = {};
    unawaited(_send('update', now, ended));
  }

  void _stopTimer() {
    _checkpoint?.cancel();
    _checkpoint = null;
  }

  void _hide() {
    _stopTimer();
    _available = false;
    _shown = false;
    unawaited(_invoke('hide'));
  }

  void dispose() {
    if (_available) _finish(_clock().millisecondsSinceEpoch);
    _hide();
    _live.clear();
    _previousOwner.clear();
  }

  Future<bool> _send(
    String method,
    int now, [
    Map<_Key, _Row> ended = const {},
    int? lastSeen,
  ]) {
    List<Map<String, Object>> rows(Map<_Key, _Row> entries) => [
      for (final e in entries.entries)
        {
          'id': e.value.id,
          'name': e.value.name,
          'incoming': e.key.incoming,
          'kind': e.value.kind,
          'start': e.value.start,
        },
    ];
    final colors = specForAccent(_accent!);
    return _invoke(method, {
      'scope': _scopeKey,
      'preview': preview,
      'theme': _theme!.name,
      'light': colors.lightPrimary.toARGB32(),
      'dark': colors.darkPrimary.toARGB32(),
      'now': now,
      'live': rows(_live),
      'ended': rows(ended),
      if (ended.isNotEmpty) 'endedAt': lastSeen ?? now,
    });
  }

  Future<bool> _invoke(String method, [Object? arguments]) async {
    try {
      return await channel.invokeMethod<bool>(method, arguments) ?? false;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }
}

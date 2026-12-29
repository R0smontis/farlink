import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../theme/farlink_theme.dart';
import '../ui/connection_history_page.dart';
import '../ui/widgets/mobile_page_route.dart';
import 'android_host_events.dart';
import 'connection_history_store.dart';
import 'farlink_controller.dart';
import 'farlink_models.dart';

/// One observer per engine, independent of the current route or home toolbar.
abstract final class ConnectionHistory {
  static const _channel = MethodChannel('cn.farlink.app/connection-history');
  static ProviderSubscription<FarlinkAppState>? _subscription;
  static ConnectionHistoryRecorder? _recorder;
  static final _viewId = ValueNotifier<int?>(null);
  static ValueListenable<int?> get viewId => _viewId;
  static _HistoryPresentation? _presentation;
  static Future<bool>? _desktopRequest;
  static _AndroidHostObserver? _host;
  static FarlinkAppState Function()? _read;
  static late TargetPlatform _platform;

  static void attach(
    WidgetRef ref, {
    bool preview = false,
    @visibleForTesting TargetPlatform? platform,
  }) {
    dispose();
    final controller = ref.read(farlinkControllerProvider.notifier);
    _read = () => ref.read(farlinkControllerProvider);
    _platform =
        platform ??
        (Platform.isMacOS ? TargetPlatform.macOS : defaultTargetPlatform);
    final native = _platform == TargetPlatform.macOS;
    _channel.setMethodCallHandler((call) async {
      switch (call.method) {
        case 'activity':
          controller.recordAppActivity();
        case 'closed':
          if (call.arguments case final int id) {
            if (id == _viewId.value) {
              _dismiss(nativeClosed: true);
            } else if (_presentation?.opening != null) {
              _presentation?.closedDuringOpen = id;
            }
          }
        default:
          throw MissingPluginException();
      }
    });
    _subscription = ref.listenManual(farlinkControllerProvider, (before, next) {
      if (before != null &&
          identical(before.snapshot, next.snapshot) &&
          before.themeMode == next.themeMode &&
          before.accentColor == next.accentColor &&
          before.activeSessionId == next.activeSessionId &&
          before.preparingDisplay == next.preparingDisplay &&
          identical(before.sessionOverrides, next.sessionOverrides) &&
          before.fileTransferRemoteId == next.fileTransferRemoteId &&
          before.fileTransferDeviceName == next.fileTransferDeviceName) {
        return;
      }
      // Mobile startup is asynchronous. Determine preview status only once
      // a loaded snapshot exists, otherwise every mobile build looks offline.
      if (_recorder == null && !next.snapshot.coreLoaded) return;
      final recorder = _recorder ??= ConnectionHistoryRecorder(
        channel: _channel,
        preview: preview || !controller.hasLiveCore,
        useLocalStore: !native,
        onHide: () {
          _host?.dispose();
          _host = null;
          _dismiss();
        },
      );
      recorder.observe(next, tool: ref.read(sessionToolIntentProvider));
      if (_platform == TargetPlatform.android &&
          !recorder.preview &&
          recorder._available) {
        _host ??= _AndroidHostObserver(observeAndroidHost)..start();
      }
    }, fireImmediately: true);
  }

  static void observeAndroidHost(Map<String, dynamic> status) {
    final state = _read?.call();
    if (state != null) _recorder?.observeAndroidHost(state, status);
  }

  /// Only for independently established file links. A reused session is
  /// already represented by its control row.
  static VoidCallback androidFilesOpened(DeviceEntry device) {
    final recorder = _recorder;
    final state = _read?.call();
    if (recorder == null || state == null) return () {};
    final token = recorder.startFiles(state, device);
    return () {
      if (identical(recorder, _recorder)) {
        recorder.endFiles(_read!(), token);
      }
    };
  }

  static Future<bool> show([BuildContext? context]) async {
    final recorder = _recorder;
    if (recorder == null || !recorder._available) return false;
    if (!recorder.useLocalStore) return recorder.show();
    final navigator = context != null && context.mounted
        ? Navigator.maybeOf(context, rootNavigator: true)
        : null;
    final desktop =
        _platform == TargetPlatform.windows ||
        _platform == TargetPlatform.linux;
    if (!desktop && navigator == null) return false;
    final current = _presentation;
    if (current?.route != null) return true;
    if (current?.opening != null) return current!.opening!;
    unawaited(recorder.show());
    final presentation = _presentation ??= _HistoryPresentation(
      recorder._store!,
    );
    final request = presentation.opening = _open(
      presentation,
      navigator,
      desktop,
      _desktopRequest,
    );
    if (desktop) _desktopRequest = request;
    try {
      return await request;
    } finally {
      if (identical(_desktopRequest, request)) _desktopRequest = null;
      presentation.opening = null;
    }
  }

  static Future<bool> _open(
    _HistoryPresentation presentation,
    NavigatorState? navigator,
    bool desktop,
    Future<bool>? previous,
  ) async {
    if (desktop) {
      // Both runners reuse their window. Complete an invalidated open and
      // retire its view before asking for a window in the next account.
      if (previous != null) {
        await previous;
        if (!presentation.visible.value) return false;
      }
      int? id;
      try {
        final engine = WidgetsBinding.instance.platformDispatcher.engineId;
        id = await _channel.invokeMethod<int>('open', {
          if (engine != null) 'engineId': engine,
          'title': '连接记录',
          'width': 920.0,
          'height': 600.0,
        });
      } on MissingPluginException {
        // Older runners can still use the in-app page.
      } on PlatformException {
        // A secondary view can be unavailable during window teardown.
      }
      if (id != null && id == presentation.closedDuringOpen) {
        if (identical(_presentation, presentation)) {
          _dismiss(nativeClosed: true);
        }
        return false;
      }
      if (id ==
          WidgetsBinding.instance.platformDispatcher.implicitView?.viewId) {
        id = null;
      }
      if (!presentation.visible.value) {
        if (id != null && id >= 0 && id != _viewId.value) {
          await _closeWindow(id);
        }
        return false;
      }
      if (id != null && id >= 0) {
        _viewId.value = id;
        return true;
      }
      if (_viewId.value != null) return true;
    }
    if (navigator == null || !navigator.mounted) {
      _dismiss();
      return false;
    }
    Widget page(BuildContext context) =>
        presentation.page(() => navigator.maybePop());
    final route = presentation.route = desktop
        ? PageRouteBuilder<void>(
            pageBuilder: (context, _, _) => page(context),
            transitionsBuilder: (_, animation, _, child) =>
                FadeTransition(opacity: animation, child: child),
          )
        : MobileSecondaryPageRoute<void>(builder: page);
    unawaited(navigator.push<void>(route));
    // Keep the privacy guard alive through the reverse route animation.
    unawaited(
      route.completed.then((_) {
        if (identical(_presentation, presentation)) _presentation = null;
      }),
    );
    return true;
  }

  static Widget window(int id) => id == _viewId.value
      ? _presentation?.page(_dismiss, standalone: true) ??
            const SizedBox.shrink()
      : const SizedBox.shrink();

  static Future<void> _closeWindow(int id) async {
    try {
      await _channel.invokeMethod<void>('close', {'viewId': id});
    } on MissingPluginException {
      // The view is already detached.
    } on PlatformException {
      // Never reattach a window after a privacy transition.
    }
  }

  static void _dismiss({bool nativeClosed = false}) {
    final presentation = _presentation;
    _presentation = null;
    presentation?.visible.value = false;
    final route = presentation?.route;
    if (route != null) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (route.isActive && route.navigator?.mounted == true) {
          route.navigator!.removeRoute(route);
        }
      });
    }
    final id = _viewId.value;
    _viewId.value = null;
    if (id != null && !nativeClosed) unawaited(_closeWindow(id));
  }

  static void dispose() {
    _subscription?.close();
    _subscription = null;
    _read = null;
    _channel.setMethodCallHandler(null);
    _recorder?.dispose();
    _recorder = null;
  }
}

class _HistoryPresentation {
  _HistoryPresentation(this.store);
  final ConnectionHistoryStore store;
  final visible = ValueNotifier(true);
  PageRoute<void>? route;
  Future<bool>? opening;
  int? closedDuringOpen;

  Widget page(VoidCallback close, {bool standalone = false}) =>
      ValueListenableBuilder(
        valueListenable: visible,
        builder: (_, allowed, _) => allowed
            ? ConnectionHistoryPage(
                key: ObjectKey(visible),
                store: store,
                onClose: close,
                standalone: standalone,
              )
            : const SizedBox.shrink(),
      );
}

/// Share the native transition stream with all mounted host cards. A newer
/// event supersedes any pending initial or foreground snapshot.
class _AndroidHostObserver with WidgetsBindingObserver {
  _AndroidHostObserver(this.onStatus);
  final ValueChanged<Map<String, dynamic>> onStatus;
  late final StreamSubscription<Map<String, dynamic>> _events;
  int _request = 0;

  void start() {
    WidgetsBinding.instance.addObserver(this);
    _events = AndroidHostEvents.changes.listen((status) {
      ++_request;
      onStatus(status);
    });
    unawaited(_refresh());
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) unawaited(_refresh());
  }

  Future<void> _refresh() async {
    final request = ++_request;
    try {
      final status = await AndroidHostEvents.channel
          .invokeMapMethod<String, dynamic>('status');
      if (status != null && _request == request) onStatus(status);
    } on MissingPluginException {
      return;
    } on PlatformException {
      // A transient status error is not evidence of a disconnect.
    }
  }

  void dispose() {
    ++_request;
    unawaited(_events.cancel());
    WidgetsBinding.instance.removeObserver(this);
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

bool _hasCredential(CoreSnapshot s, String text) =>
    [s.local.password, s.local.lanPassword].any(
      (secret) =>
          secret.isNotEmpty &&
          (text == secret || secret.length >= 4 && text.contains(secret)),
    );

String _deviceId(CoreSnapshot s, String raw) {
  final id = historyDeviceId(raw);
  return _hasCredential(s, id) ? '' : id;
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
  if (isGenericPlaceholderDeviceName(name) &&
      name.toLowerCase().contains('android')) {
    return 'Android 设备';
  }
  final text = name.trim();
  if (!isHistoryLabel(text) ||
      text == raw ||
      text == id ||
      _hasCredential(snapshot, text)) {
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
    this.useLocalStore = false,
    this.onHide,
    DateTime Function()? clock,
  }) : _clock = clock ?? DateTime.now;

  final MethodChannel channel;
  final bool preview;
  final bool useLocalStore;
  final VoidCallback? onHide;
  ConnectionHistoryStore? _store;
  ConnectionHistoryStore? get store => _store;
  (_Key, _Row)? _androidHost;
  (_Key, _Row)? _androidFiles;
  int _sequence = 0;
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

  void observeAndroidHost(FarlinkAppState state, Map<String, dynamic> status) {
    if (state.snapshot.local.platform != 'android') return;
    final phase = status['phase'];
    if (status['enabled'] != true ||
        (phase != 'controlling' && phase != 'viewing')) {
      if (_androidHost == null) return;
      _androidHost = null;
    } else {
      if (!_available || state.appLocked) return;
      // 'deviceId' identifies this phone, not the controller. Native only
      // provides a peer label, which can also be a transient LAN address.
      final peer = status['peer'];
      final match = peer is String
          ? RegExp(r'^(?:C-)?([0-9]{9})$').firstMatch(peer.trim())
          : null;
      final id = _deviceId(state.snapshot, match?.group(1) ?? '');
      final kind = phase == 'viewing' ? 'watch' : 'control';
      final previous = _androidHost?.$2;
      if (previous?.id == id && previous?.kind == kind) return;
      final same = previous?.id == id;
      _androidHost = (
        same
            ? _androidHost!.$1
            : (incoming: true, peer: 'android/host', generation: ++_sequence),
        (
          id: id,
          name: _label(state.snapshot, id, '远程设备', ''),
          kind: kind,
          start: same ? previous!.start : _clock().millisecondsSinceEpoch,
        ),
      );
    }
    observe(state);
  }

  int startFiles(FarlinkAppState state, DeviceEntry device) {
    if (!_available ||
        state.appLocked ||
        state.snapshot.local.platform != 'android') {
      return -1;
    }
    final id = _deviceId(
      state.snapshot,
      device.lanDeviceId.isEmpty ? device.id : device.lanDeviceId,
    );
    final token = ++_sequence;
    _androidFiles = (
      (incoming: false, peer: 'android/files', generation: token),
      (
        id: id,
        name: _label(state.snapshot, id, device.displayName, device.id),
        kind: 'files',
        start: _clock().millisecondsSinceEpoch,
      ),
    );
    observe(state);
    return token;
  }

  void endFiles(FarlinkAppState state, int token) {
    if (_androidFiles?.$1.generation != token) return;
    _androidFiles = null;
    observe(state);
  }

  void observe(FarlinkAppState state, {SessionToolIntent? tool}) {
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
      _store = null;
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

    // Mobile bridges publish only the current session via sessionOverrides.
    // Never revive a desktop override after the core has removed its row.
    final mobile = state.mobileViewer ? state.activeSession : null;
    final sessions =
        mobile == null ||
            s.sessions.any((row) => row.remoteId == mobile.remoteId)
        ? s.sessions
        : [...s.sessions, mobile];
    for (final row in sessions) {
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
      final kind = switch ((control, files)) {
        (true, _) when state.preparingDisplay || old?.kind == 'display' =>
          'display',
        _ when (control || !files) && (row.watchOnly || row.viewOnlyLocked) =>
          'watch',
        (true, false)
            when tool == SessionToolIntent.files ||
                (old?.kind == 'files' && s.local.platform == 'linux') =>
          'files',
        (true, false)
            when tool == SessionToolIntent.ports ||
                (old?.kind == 'tool' && s.local.platform == 'linux') =>
          'tool',
        (true, _) => 'control',
        (false, true) => 'files',
        _ => old?.kind ?? 'tool',
      };
      final id = _deviceId(s, row.lanDeviceId.isEmpty ? peer : row.lanDeviceId);
      final fileName = files && !control ? state.fileTransferDeviceName : null;
      final label = _label(s, id, fileName ?? row.displayName, peer);
      final elapsed = (row.elapsedSeconds ?? 0).clamp(0, now ~/ 1000);
      next[key] = (
        id: id,
        name: !control && !files && old != null ? old.name : label,
        kind: kind,
        start: old?.start ?? (now - elapsed * 1000).clamp(1, now),
      );
    }
    for (final row in s.incomingSessions) {
      if (row.remoteId.isEmpty || row.ticket <= 0) continue;
      final key = (incoming: true, peer: row.remoteId, generation: row.ticket);
      if (!belongsHere(key)) continue;
      final id = _deviceId(s, row.deviceId);
      next[key] = (
        id: id,
        name: _label(s, id, row.displayName, row.remoteId),
        kind: row.displayDeviceId.isNotEmpty
            ? 'display'
            : row.dataOnly
            ? 'files'
            : row.watchOnly
            ? 'watch'
            : 'control',
        start: row.startedAt.millisecondsSinceEpoch.clamp(1, now),
      );
    }
    if (_androidHost case (final key, final row)) {
      if (belongsHere(key) && s.incomingSessions.isEmpty) next[key] = row;
    }
    if (_androidFiles case (final key, final row)) {
      if (belongsHere(key)) next[key] = row;
    }
    _previousOwner.retainAll(carried);
    if (mapEquals(next, _live) && !resumed) {
      if (!useLocalStore && restyle && _shown) unawaited(_send('update', now));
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
    onHide?.call();
    if (!useLocalStore) unawaited(_invoke('hide'));
  }

  void dispose() {
    _finish(_suspendedAt ?? _clock().millisecondsSinceEpoch);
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
    if (useLocalStore) {
      final store = _store ??= ConnectionHistoryStore(
        scope: _scopeKey,
        preview: preview,
      );
      List<ConnectionHistoryEntry> rows(Map<_Key, _Row> entries, {int? end}) =>
          [
            for (final e in entries.entries)
              ConnectionHistoryEntry(
                id: e.value.id,
                name: e.value.name,
                incoming: e.key.incoming,
                kind: e.value.kind,
                start: e.value.start,
                end: end == null
                    ? null
                    : end < e.value.start
                    ? e.value.start
                    : end,
              ),
          ];
      return store
          .update(
            live: rows(_live),
            finished: rows(ended, end: lastSeen ?? now),
            now: now,
            persist: method != 'show' && (_live.isNotEmpty || ended.isNotEmpty),
          )
          .then((_) => true);
    }
    List<Map<String, Object>> rows(Map<_Key, _Row> entries) => [
      for (final e in entries.entries)
        {
          'id': e.value.id,
          'name': e.value.name,
          'incoming': e.key.incoming,
          // Keep the archive readable by macOS clients predating watch-only rows.
          'kind': e.value.kind == 'watch' ? 'control' : e.value.kind,
          if (e.value.kind == 'watch') 'watchOnly': true,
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

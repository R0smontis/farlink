import 'dart:convert';
import 'dart:ffi';
import 'dart:io';
import 'dart:isolate';

import 'package:ffi/ffi.dart';

import 'app_access_lock.dart';

final class FarlinkCoreOpaque extends Opaque {}

typedef _AbiVersionNative = Uint32 Function();
typedef _AbiVersionDart = int Function();

typedef _CreateNative = Pointer<FarlinkCoreOpaque> Function(Pointer<Utf8>);
typedef _CreateDart = Pointer<FarlinkCoreOpaque> Function(Pointer<Utf8>);

typedef _StartNative = Int32 Function(Pointer<FarlinkCoreOpaque>);
typedef _StartDart = int Function(Pointer<FarlinkCoreOpaque>);

typedef _TickNative = Void Function(Pointer<FarlinkCoreOpaque>, Int32);
typedef _TickDart = void Function(Pointer<FarlinkCoreOpaque>, int);

typedef _DestroyNative = Void Function(Pointer<FarlinkCoreOpaque>);
typedef _DestroyDart = void Function(Pointer<FarlinkCoreOpaque>);

typedef _StateVersionNative = Uint64 Function(Pointer<FarlinkCoreOpaque>);
typedef _StateVersionDart = int Function(Pointer<FarlinkCoreOpaque>);

typedef _SnapshotNative = Pointer<Utf8> Function(Pointer<FarlinkCoreOpaque>);
typedef _SnapshotDart = Pointer<Utf8> Function(Pointer<FarlinkCoreOpaque>);

typedef _FreeStrNative = Void Function(Pointer<Utf8>);
typedef _FreeStrDart = void Function(Pointer<Utf8>);

typedef _AppLockNative = Int32 Function(
  Pointer<FarlinkCoreOpaque>, Int32, Pointer<Utf8>, Pointer<Utf8>, Int32, Int32,
);
typedef _AppLockDart = int Function(
  Pointer<FarlinkCoreOpaque>, int, Pointer<Utf8>, Pointer<Utf8>, int, int,
);

typedef _ConnectNative =
    Int32 Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Pointer<Utf8>,
      Int32,
      Int32,
    );
typedef _ConnectDart =
    int Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Pointer<Utf8>,
      int,
      int,
    );

typedef _ConnectLanNative =
    Pointer<Utf8> Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Uint32,
      Pointer<Utf8>,
      Int32,
      Pointer<Utf8>,
      Int32,
    );
typedef _ConnectLanDart =
    Pointer<Utf8> Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      int,
      Pointer<Utf8>,
      int,
      Pointer<Utf8>,
      int,
    );

typedef _ConnectProfileNative =
    Int32 Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Pointer<Utf8>,
      Int32,
      Int32,
      Int32,
      Int32,
    );
typedef _ConnectProfileDart =
    int Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Pointer<Utf8>,
      int,
      int,
      int,
      int,
    );

typedef _ConnectLanProfileNative =
    Pointer<Utf8> Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Uint32,
      Pointer<Utf8>,
      Int32,
      Pointer<Utf8>,
      Int32,
      Int32,
      Int32,
    );
typedef _ConnectLanProfileDart =
    Pointer<Utf8> Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      int,
      Pointer<Utf8>,
      int,
      Pointer<Utf8>,
      int,
      int,
      int,
    );

typedef _VoidStrNative =
    Void Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>);
typedef _VoidStrDart = void Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>);

typedef _IntStrNative =
    Int32 Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>);
typedef _IntStrDart = int Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>);

typedef _IntStr2Native =
    Int32 Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, Pointer<Utf8>);
typedef _IntStr2Dart =
    int Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, Pointer<Utf8>);

typedef _VoidCoreNative = Void Function(Pointer<FarlinkCoreOpaque>);
typedef _VoidCoreDart = void Function(Pointer<FarlinkCoreOpaque>);

typedef _IntIntNative = Int32 Function(Pointer<FarlinkCoreOpaque>, Int32);
typedef _IntIntDart = int Function(Pointer<FarlinkCoreOpaque>, int);

typedef _VoidIntNative = Void Function(Pointer<FarlinkCoreOpaque>, Int32);
typedef _VoidIntDart = void Function(Pointer<FarlinkCoreOpaque>, int);

typedef _Account3Native =
    Void Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Pointer<Utf8>,
      Pointer<Utf8>,
    );
typedef _Account3Dart =
    void Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Pointer<Utf8>,
      Pointer<Utf8>,
    );

typedef _SessionSuperScreenNative =
    Int32 Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Int32,
      Int32,
      Int32,
      Int32,
    );
typedef _SessionSuperScreenDart =
    int Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      int,
      int,
      int,
      int,
    );

typedef _SessionQualityNative =
    Int32 Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Int32,
      Int32,
      Int32,
      Int32,
    );
typedef _SessionQualityDart =
    int Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, int, int, int, int);

typedef _SessionStrIntNative =
    Int32 Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, Int32);
typedef _SessionStrIntDart =
    int Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, int);

typedef _SendMouseNative =
    Void Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Int32,
      Float,
      Float,
      Float,
      Float,
      Float,
    );
typedef _SendMouseDart =
    void Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      int,
      double,
      double,
      double,
      double,
      double,
    );

typedef _SendRelativeMouseNative =
    Void Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, Double, Double);
typedef _SendRelativeMouseDart =
    void Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, double, double);
typedef _SendKeyNative =
    Void Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, Int32, Int32);
typedef _SendKeyDart =
    void Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>, int, int);

typedef _FilesCommandNative =
    Pointer<Utf8> Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Pointer<Utf8>,
    );
typedef _FilesCommandDart =
    Pointer<Utf8> Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Pointer<Utf8>,
    );

typedef _InspectServerCertNative =
    Pointer<Utf8> Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      Int32,
    );
typedef _InspectServerCertDart =
    Pointer<Utf8> Function(
      Pointer<FarlinkCoreOpaque>,
      Pointer<Utf8>,
      int,
    );

typedef _JsonStrCommandNative =
    Pointer<Utf8> Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>);
typedef _JsonStrCommandDart =
    Pointer<Utf8> Function(Pointer<FarlinkCoreOpaque>, Pointer<Utf8>);

class FarlinkFileTransferException implements Exception {
  const FarlinkFileTransferException(this.code);
  final String code;
  @override
  String toString() => code;
}

class FarlinkFileTransferTask {
  const FarlinkFileTransferTask({
    required this.id,
    required this.name,
    this.localPath = '',
    required this.size,
    required this.transferred,
    required this.rateBps,
    this.paused = false,
    required this.receiving,
    required this.status,
  });
  factory FarlinkFileTransferTask.fromJson(Map<String, dynamic> json) =>
      FarlinkFileTransferTask(
        id: (json['id'] as num).toInt(),
        name: json['name'] as String,
        localPath: json['local_path'] as String? ?? '',
        size: (json['size'] as num).toInt(),
        transferred: (json['transferred'] as num).toInt(),
        rateBps: (json['rate_bps'] as num).toInt(),
        receiving: json['receiving'] as bool,
        paused: json['paused'] == true,
        status: json['status'] as String,
      );
  final bool paused;
  final int id;
  final String name;
  final String localPath;
  final int size;
  final int transferred;
  final int rateBps;
  final bool receiving;
  final String status;
  bool get canCancel =>
      status == 'queued' || status == 'sending' || status == 'receiving';
}

class FarlinkFileBrowserEvent {
  const FarlinkFileBrowserEvent({required this.id, required this.result});
  final int id;
  final Map<String, dynamic> result;
}

class FarlinkFileTransferSnapshot {
  const FarlinkFileTransferSnapshot({
    required this.connected,
    required this.authorized,
    this.pauseSupported = false,
    required this.browserSupported,
    required this.generation,
    required this.tasks,
    required this.events,
  });
  factory FarlinkFileTransferSnapshot.fromJson(Map<String, dynamic> json) =>
      FarlinkFileTransferSnapshot(
        connected: json['connected'] as bool,
        authorized: json['authorized'] as bool,
        browserSupported: json['browser_supported'] as bool,
        pauseSupported: json['pause_supported'] == true,
        generation: (json['generation'] as num).toInt(),
        tasks: (json['tasks'] as List<dynamic>)
            .map(
              (task) => FarlinkFileTransferTask.fromJson(
                task as Map<String, dynamic>,
              ),
            )
            .toList(),
        events: (json['events'] as List<dynamic>)
            .map(
              (event) => FarlinkFileBrowserEvent(
                id: (event['id'] as num).toInt(),
                result: event['result'] as Map<String, dynamic>,
              ),
            )
            .toList(),
      );
  final bool pauseSupported;
  final bool connected;
  final bool authorized;
  final bool browserSupported;
  final int generation;
  final List<FarlinkFileTransferTask> tasks;
  final List<FarlinkFileBrowserEvent> events;
}

/// Connection-scoped production file engine. `open` must follow explicit local
/// consent: compatible peers may then browse this user's disk until disconnect.
abstract interface class FarlinkFileTransferClient {
  void open();
  FarlinkFileTransferSnapshot poll();
  int list(String path, {required bool local});
  void cancelList(int id);
  int mkdir(String path, String name, {required bool local});
  void send(String path);
  void copy(List<String> paths, String destination, {required bool download});
  void cancel(int id);
  void setPaused(int id, bool paused);
}

/// Optional capability of a file transfer client that renders file previews.
abstract interface class FarlinkFileThumbnailClient {
  /// Requests previews for at most 16 paths. Returns the browser event id that
  /// will carry `{ok, items: [{path, data_b64, mime}]}`, or null when the
  /// request was not accepted.
  int? thumbnails(List<String> paths, {required bool local, int size});
}

class _FfiFileTransfers
    implements FarlinkFileTransferClient, FarlinkFileThumbnailClient {
  const _FfiFileTransfers(this.core, this.remoteId);
  final FarlinkCoreFfi core;
  final String remoteId;

  Map<String, dynamic> _command(
    String op, [
    Map<String, dynamic> fields = const {},
  ]) => core._fileTransferCommand(remoteId, {'op': op, ...fields});

  @override
  void open() {
    _command('open');
  }

  @override
  FarlinkFileTransferSnapshot poll() =>
      FarlinkFileTransferSnapshot.fromJson(_command('poll'));
  @override
  int list(String path, {required bool local}) =>
      (_command('list', {'path': path, 'local': local})['id'] as num).toInt();
  @override
  void cancelList(int id) {
    _command('cancel_list', {'id': id});
  }

  @override
  int mkdir(String path, String name, {required bool local}) =>
      (_command('mkdir', {'path': path, 'name': name, 'local': local})['id']
              as num)
          .toInt();

  @override
  void send(String path) {
    _command('send', {'path': path});
  }

  @override
  void copy(List<String> paths, String destination, {required bool download}) {
    _command('copy', {
      'paths': paths,
      'destination': destination,
      'download': download,
    });
  }

  @override
  void setPaused(int id, bool paused) {
    _command(paused ? 'pause' : 'resume', {'id': id});
  }

  @override
  void cancel(int id) {
    _command('cancel', {'id': id});
  }

  @override
  int? thumbnails(List<String> paths, {required bool local, int size = 96}) {
    if (paths.isEmpty) return null;
    try {
      final res = _command('thumbnails', {
        'paths': paths,
        'local': local,
        'size': size,
      });
      return (res['id'] as num?)?.toInt();
    } on FarlinkFileTransferException {
      return null;
    }
  }
}

extension FarlinkHostedFileSending on FarlinkFileTransferClient {
  void confirmHostDrop({required int ticket, required int token, required int id}) {
    final client = this;
    if (client is! _FfiFileTransfers) {
      throw const FarlinkFileTransferException('core_unavailable');
    }
    client._command('host_drop_send', {'id': id, 'token': token, 'ticket': ticket});
  }
}

/// Direct `dart:ffi` bridge to `libfarlink_core` across macOS, Windows,
/// Linux, Android, and iOS.
class FarlinkCoreFfi {
  // FarlinkCoreStartResult in farlink_core.h. Only contention is retryable.
  static const startProfileBusy = -2;
  static const startProfileUnavailable = -3;

  FarlinkCoreFfi._(this._lib)
    : _abiVersion = _lib.lookupFunction<_AbiVersionNative, _AbiVersionDart>(
        'farlink_core_abi_version',
      ),
      _create = _lib.lookupFunction<_CreateNative, _CreateDart>(
        'farlink_core_create',
      ),
      _start = _lib.lookupFunction<_StartNative, _StartDart>(
        'farlink_core_start',
      ),
      _tick = _lib.lookupFunction<_TickNative, _TickDart>('farlink_core_tick'),
      _destroy = _lib.lookupFunction<_DestroyNative, _DestroyDart>(
        'farlink_core_destroy',
      ),
      _stateVersion = _lib
          .lookupFunction<_StateVersionNative, _StateVersionDart>(
            'farlink_core_state_version',
          ),
      _snapshotJson = _lib.lookupFunction<_SnapshotNative, _SnapshotDart>(
        'farlink_core_snapshot_json',
      ),
      _freeString = _lib.lookupFunction<_FreeStrNative, _FreeStrDart>(
        'farlink_core_free_string',
      ),
      _connect = _lib.lookupFunction<_ConnectNative, _ConnectDart>(
        'farlink_core_connect',
      ),
      _connectLan = _lib.lookupFunction<_ConnectLanNative, _ConnectLanDart>(
        'farlink_core_connect_lan',
      ),
      _disconnect = _lib.lookupFunction<_VoidStrNative, _VoidStrDart>(
        'farlink_core_disconnect',
      ),
      _cancelConnect = _lib.lookupFunction<_VoidStrNative, _VoidStrDart>(
        'farlink_core_cancel_connect',
      ),
      _reconnectSignal = _lib.lookupFunction<_StartNative, _StartDart>(
        'farlink_core_reconnect_signal',
      ),
      _renameDevice = _lib.lookupFunction<_IntStr2Native, _IntStr2Dart>(
        'farlink_core_rename_device',
      ),
      _deleteDevice = _lib.lookupFunction<_IntStrNative, _IntStrDart>(
        'farlink_core_delete_device',
      ),
      _wakeDevice = _lib.lookupFunction<_IntStrNative, _IntStrDart>(
        'farlink_core_wake_device',
      ),
      _accountLogin = _lib.lookupFunction<_Account3Native, _Account3Dart>(
        'farlink_core_account_login',
      ),
      _accountRegister = _lib.lookupFunction<_Account3Native, _Account3Dart>(
        'farlink_core_account_register',
      ),
      _accountSync = _lib.lookupFunction<_VoidCoreNative, _VoidCoreDart>(
        'farlink_core_account_sync',
      ),
      _accountLogout = _lib.lookupFunction<_VoidCoreNative, _VoidCoreDart>(
        'farlink_core_account_logout',
      ),
      _accountRevokeDevice = _lib.lookupFunction<_VoidStrNative, _VoidStrDart>(
        'farlink_core_account_revoke_device',
      ),
      _removeTrustedDevice = _lib.lookupFunction<_IntStrNative, _IntStrDart>(
        'farlink_core_remove_trusted_device',
      ),
      _setTrustedOnly = _lib.lookupFunction<_IntIntNative, _IntIntDart>(
        'farlink_core_set_trusted_only',
      ),
      _sessionSetQuality = _lib
          .lookupFunction<_SessionQualityNative, _SessionQualityDart>(
            'farlink_core_session_set_quality',
          ),
      _sessionSelectDisplay = _lib
          .lookupFunction<_SessionStrIntNative, _SessionStrIntDart>(
            'farlink_core_session_select_display',
          ),
      _sessionSetWatchOnly = _lib
          .lookupFunction<_SessionStrIntNative, _SessionStrIntDart>(
            'farlink_core_session_set_watch_only',
          ),
      _sessionSetCursorMode = _lib
          .lookupFunction<_SessionStrIntNative, _SessionStrIntDart>(
            'farlink_core_session_set_cursor_mode',
          ),
      _sessionSetAudioMuted = _lib
          .lookupFunction<_SessionStrIntNative, _SessionStrIntDart>(
            'farlink_core_session_set_audio_muted',
          ),
      _sessionSetVolume = _lib
          .lookupFunction<_SessionStrIntNative, _SessionStrIntDart>(
            'farlink_core_session_set_volume',
          ),
      _sessionSetHostMute = _lib
          .lookupFunction<_SessionStrIntNative, _SessionStrIntDart>(
            'farlink_core_session_set_host_mute',
          ),
      _sessionSetPrivacy = _lib
          .lookupFunction<_SessionStrIntNative, _SessionStrIntDart>(
            'farlink_core_session_set_privacy',
          ),
      _sendMouse = _lib.lookupFunction<_SendMouseNative, _SendMouseDart>(
        'farlink_core_send_mouse',
      ),
      _sendKey = _lib.lookupFunction<_SendKeyNative, _SendKeyDart>(
        'farlink_core_send_key',
      ),
      _openPermissionSettings = _lib
          .lookupFunction<_VoidIntNative, _VoidIntDart>(
            'farlink_core_open_permission_settings',
          ),
      _updateSettingsJson = _lib.lookupFunction<_IntStrNative, _IntStrDart>(
        'farlink_core_update_settings_json',
      );

  // Keep dynamic library handle alive for the lifetime of the FFI instance.
  // ignore: unused_field
  final DynamicLibrary _lib;
  Pointer<FarlinkCoreOpaque>? _handle;
  int _inFlightInspections = 0;
  bool _disposePending = false;
  static FarlinkCoreFfi? _activeInstance;

  /// Borrow the controller's running desktop core; never start a second engine.
  static FarlinkCoreFfi? get activeInstance => _activeInstance;

  late final _AppLockDart? _appLock =
      _lib.providesSymbol('farlink_core_app_lock')
      ? _lib.lookupFunction<_AppLockNative, _AppLockDart>('farlink_core_app_lock')
      : null;

  bool get supportsAppLock => _appLock != null;

  late final int? _inspectServerCertAddr =
      _lib.providesSymbol('farlink_core_inspect_server_cert_json')
      ? _lib
            .lookup<NativeFunction<_InspectServerCertNative>>(
              'farlink_core_inspect_server_cert_json',
            )
            .address
      : null;

  late final int _freeStringAddr = _lib
      .lookup<NativeFunction<_FreeStrNative>>('farlink_core_free_string')
      .address;

  late final _JsonStrCommandDart? _trustServerCert =
      _lib.providesSymbol('farlink_core_trust_server_cert_json')
      ? _lib.lookupFunction<_JsonStrCommandNative, _JsonStrCommandDart>(
          'farlink_core_trust_server_cert_json',
        )
      : null;

  late final _StartDart? _clearTrustedServerCert =
      _lib.providesSymbol('farlink_core_clear_trusted_server_cert')
      ? _lib.lookupFunction<_StartNative, _StartDart>(
          'farlink_core_clear_trusted_server_cert',
        )
      : null;

  late final _SessionSuperScreenDart? _sessionSetSuperScreen =
      _lib.providesSymbol('farlink_core_session_set_super_screen')
      ? _lib.lookupFunction<_SessionSuperScreenNative, _SessionSuperScreenDart>(
          'farlink_core_session_set_super_screen',
        )
      : null;

  late final _SendRelativeMouseDart? _sendRelativeMouse =
      _lib.providesSymbol('farlink_core_send_relative_mouse')
      ? _lib.lookupFunction<_SendRelativeMouseNative, _SendRelativeMouseDart>(
          'farlink_core_send_relative_mouse',
        )
      : null;

  bool get supportsServerCertInspection =>
      _handle != null && _inspectServerCertAddr != null;

  static String? _inspectServerCertInIsolate(
    int handleAddr,
    int inspectAddr,
    int freeAddr,
    String host,
    int port,
  ) {
    final inspectFn =
        Pointer<NativeFunction<_InspectServerCertNative>>.fromAddress(
          inspectAddr,
        ).asFunction<_InspectServerCertDart>();
    final freeFn = Pointer<NativeFunction<_FreeStrNative>>.fromAddress(
      freeAddr,
    ).asFunction<_FreeStrDart>();
    final corePtr = Pointer<FarlinkCoreOpaque>.fromAddress(handleAddr);
    final hostPtr = host.toNativeUtf8();
    try {
      final reply = inspectFn(corePtr, hostPtr, port);
      if (reply == nullptr) return null;
      try {
        return reply.toDartString();
      } finally {
        freeFn(reply);
      }
    } finally {
      malloc.free(hostPtr);
    }
  }

  Future<String?> inspectServerCertJsonAsync(String host, int port) async {
    final handle = _handle;
    final inspectAddr = _inspectServerCertAddr;
    if (handle == null || inspectAddr == null || _disposePending) return null;
    final handleAddr = handle.address;
    final freeAddr = _freeStringAddr;
    _inFlightInspections++;
    try {
      return await Isolate.run(
        () => _inspectServerCertInIsolate(
          handleAddr,
          inspectAddr,
          freeAddr,
          host,
          port,
        ),
      );
    } finally {
      _inFlightInspections--;
      if (_disposePending && _inFlightInspections == 0) {
        final h = _handle;
        if (h != null) {
          _handle = null;
          _destroy(h);
        }
      }
    }
  }

  Map<String, dynamic>? trustServerCertJson(Map<String, dynamic> request) {
    final handle = _handle;
    final fn = _trustServerCert;
    if (handle == null || fn == null) return null;
    final payload = jsonEncode(request).toNativeUtf8();
    try {
      final reply = fn(handle, payload);
      if (reply == nullptr) return null;
      try {
        final decoded = jsonDecode(reply.toDartString());
        return decoded is Map<String, dynamic> ? decoded : null;
      } finally {
        _freeString(reply);
      }
    } finally {
      malloc.free(payload);
    }
  }

  int clearTrustedServerCert() {
    final handle = _handle;
    final fn = _clearTrustedServerCert;
    if (handle == null || fn == null) return -1;
    return fn(handle);
  }

  AppLockResult appLock(
    AppLockAction action, {
    String? currentPassword,
    String? newPassword,
    int idleMinutes = 0,
    bool lockOnStart = false,
  }) {
    final handle = _handle;
    final command = _appLock;
    if (handle == null || command == null) return AppLockResult.unavailable;
    // Embedded NUL would let the C ABI authenticate only a password prefix.
    if (currentPassword?.contains('\u0000') == true) {
      return AppLockResult.wrongPassword;
    }
    if (newPassword?.contains('\u0000') == true) return AppLockResult.invalid;
    final current = currentPassword?.toNativeUtf8() ?? nullptr;
    final next = newPassword?.toNativeUtf8() ?? nullptr;
    try {
      return AppLockResult.fromCore(command(
        handle, action.index, current, next, idleMinutes, lockOnStart ? 1 : 0,
      ));
    } finally {
      _freeAppPassword(current);
      _freeAppPassword(next);
    }
  }

  static void _freeAppPassword(Pointer<Utf8> password) {
    if (password == nullptr) return;
    final length = password.length;
    password.cast<Uint8>().asTypedList(length).fillRange(0, length, 0);
    malloc.free(password);
  }

  late final _FilesCommandDart _filesCommand = _lib
      .lookupFunction<_FilesCommandNative, _FilesCommandDart>(
        'farlink_core_files_command_json',
      );

  FarlinkFileTransferClient? fileTransfers(String remoteId) =>
      _handle != null && _lib.providesSymbol('farlink_core_files_command_json')
      ? _FfiFileTransfers(this, remoteId)
      : null;

  late final _FilesCommandDart _sessionTool = _lib
      .lookupFunction<_FilesCommandNative, _FilesCommandDart>(
        'farlink_core_session_tool_json',
      );

  Map<String, dynamic>? sessionTool(
    String remoteId,
    Map<String, dynamic> command,
  ) {
    if (_handle == null ||
        !_lib.providesSymbol('farlink_core_session_tool_json')) {
      return null;
    }
    return _jsonSessionCommand(_sessionTool, remoteId, command);
  }

  Map<String, dynamic> _fileTransferCommand(
    String remoteId,
    Map<String, dynamic> command,
  ) {
    final result = _jsonSessionCommand(_filesCommand, remoteId, command);
    if (result == null) {
      throw const FarlinkFileTransferException('core_unavailable');
    }
    if (result['ok'] != true) {
      throw FarlinkFileTransferException(result['error'] as String);
    }
    return result;
  }

  Map<String, dynamic>? _jsonSessionCommand(
    _FilesCommandDart send,
    String remoteId,
    Map<String, dynamic> command,
  ) {
    final h = _handle;
    if (h == null) return null;
    final id = remoteId.toNativeUtf8();
    final request = jsonEncode(command).toNativeUtf8();
    try {
      final reply = send(h, id, request);
      if (reply == nullptr) return null;
      try {
        return jsonDecode(reply.toDartString()) as Map<String, dynamic>;
      } finally {
        _freeString(reply);
      }
    } finally {
      malloc.free(id);
      malloc.free(request);
    }
  }

  final _AbiVersionDart _abiVersion;
  int abiVersion() => _abiVersion();
  final _CreateDart _create;
  final _StartDart _start;
  final _TickDart _tick;
  late final _StartDart? _pumpMicrophone =
      _lib.providesSymbol('farlink_core_pump_microphone')
          ? _lib.lookupFunction<_StartNative, _StartDart>('farlink_core_pump_microphone')
          : null;
  bool pumpMicrophone() {
    final h = _handle;
    return h != null && _pumpMicrophone?.call(h) == 1;
  }
  final _DestroyDart _destroy;
  final _StateVersionDart _stateVersion;
  final _SnapshotDart _snapshotJson;
  final _FreeStrDart _freeString;
  final _ConnectDart _connect;
  final _ConnectLanDart _connectLan;
  final _VoidStrDart _disconnect;
  final _VoidStrDart _cancelConnect;
  final _StartDart _reconnectSignal;
  final _IntStr2Dart _renameDevice;
  final _IntStrDart _deleteDevice;
  final _IntStrDart _wakeDevice;
  final _Account3Dart _accountLogin;
  final _Account3Dart _accountRegister;
  final _VoidCoreDart _accountSync;
  final _VoidCoreDart _accountLogout;
  final _VoidStrDart _accountRevokeDevice;
  final _IntStrDart _removeTrustedDevice;
  final _IntIntDart _setTrustedOnly;
  final _SessionQualityDart _sessionSetQuality;
  final _SessionStrIntDart _sessionSelectDisplay;
  final _SessionStrIntDart _sessionSetWatchOnly;
  final _SessionStrIntDart _sessionSetCursorMode;
  final _SessionStrIntDart _sessionSetAudioMuted;
  final _SessionStrIntDart _sessionSetVolume;
  final _SessionStrIntDart _sessionSetHostMute;
  final _SessionStrIntDart _sessionSetPrivacy;
  final _SendMouseDart _sendMouse;
  final _SendKeyDart _sendKey;
  final _VoidIntDart _openPermissionSettings;
  final _IntStrDart _updateSettingsJson;

  Pointer<FarlinkCoreOpaque>? get rawHandle => _handle;

  int get videoCallbackSetterAddress => _lib
      .lookup<
        NativeFunction<
          Void Function(Pointer<Void>, Pointer<Void>, Pointer<Void>)
        >
      >('farlink_core_set_video_callback')
      .address;

  int? get shellDragCommandAddress =>
      _lib.providesSymbol('farlink_core_shell_drag_view')
      ? _lib.lookup<Void>('farlink_core_shell_drag_view').address
      : null;

  static DynamicLibrary _openLibrary() {
    final envPath = Platform.environment['FARLINK_CORE_LIB'];
    if (envPath != null && envPath.isNotEmpty && File(envPath).existsSync()) {
      return DynamicLibrary.open(envPath);
    }
    if (Platform.isIOS) {
      return DynamicLibrary.process();
    }
    if (Platform.isMacOS) {
      final exeDir = File(Platform.resolvedExecutable).parent.path;
      final candidates = <String>[
        '$exeDir/../Frameworks/libfarlink_core.dylib',
        '$exeDir/libfarlink_core.dylib',
        'libfarlink_core.dylib',
      ];
      for (final path in candidates) {
        if (path.startsWith('/') && !File(path).existsSync()) continue;
        try {
          return DynamicLibrary.open(path);
        } catch (_) {}
      }
      return DynamicLibrary.open('libfarlink_core.dylib');
    }
    if (Platform.isWindows) {
      return DynamicLibrary.open('farlink_core.dll');
    }
    return DynamicLibrary.open('libfarlink_core.so');
  }

  static FarlinkCoreFfi load() {
    final ffi = FarlinkCoreFfi._(_openLibrary());
    if (ffi.abiVersion() != 2) {
      throw StateError('Unsupported Farlink core ABI ${ffi.abiVersion()}');
    }
    return ffi;
  }

  int start() {
    if (_handle != null) return 0;
    // The native core embeds the release tag, including both pre counters.
    _handle = _create(nullptr);
    final result = _start(_handle!);
    if (result == 0) _activeInstance = this;
    return result;
  }

  void tick({bool lanVisible = false}) {
    final h = _handle;
    if (h == null) return;
    _tick(h, lanVisible ? 1 : 0);
  }

  int stateVersion() {
    final h = _handle;
    if (h == null) return 0;
    return _stateVersion(h);
  }

  String snapshotJson() {
    final h = _handle;
    if (h == null) return '{}';
    final ptr = _snapshotJson(h);
    if (ptr == nullptr) return '{}';
    try {
      return ptr.toDartString();
    } finally {
      _freeString(ptr);
    }
  }

  int connect({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
    int ipFamily = 0,
    bool? trueColor,
  }) {
    final h = _handle;
    if (h == null) return -1;
    final idPtr = remoteId.toNativeUtf8();
    final pwPtr = password.toNativeUtf8();
    try {
      if (_lib.providesSymbol('farlink_core_connect_profile')) {
        final call = _lib.lookupFunction<_ConnectProfileNative, _ConnectProfileDart>('farlink_core_connect_profile');
        return call(h, idPtr, pwPtr, rememberPassword ? 1 : 0, viewOnly ? 1 : 0,
            ipFamily, trueColor == null ? -1 : trueColor ? 1 : 0);
      }
      if (ipFamily != 0 || trueColor != null) return -1;
      return _connect(
        h,
        idPtr,
        pwPtr,
        rememberPassword ? 1 : 0,
        viewOnly ? 1 : 0,
      );
    } finally {
      malloc.free(idPtr);
      malloc.free(pwPtr);
    }
  }

  String? connectLan({
    required String address,
    required int port,
    required String password,
    bool rememberPassword = false,
    String savedDeviceId = '',
    bool viewOnly = false,
    int ipFamily = 0,
    bool? trueColor,
  }) {
    final h = _handle;
    if (h == null) return null;
    final addrPtr = address.toNativeUtf8();
    final pwPtr = password.toNativeUtf8();
    final devPtr = savedDeviceId.toNativeUtf8();
    try {
      final profiled = _lib.providesSymbol('farlink_core_connect_lan_profile');
      if (!profiled && (ipFamily != 0 || trueColor != null)) return null;
      final id = profiled ? _lib.lookupFunction<_ConnectLanProfileNative, _ConnectLanProfileDart>(
          'farlink_core_connect_lan_profile')(h, addrPtr, port, pwPtr, rememberPassword ? 1 : 0,
          devPtr, viewOnly ? 1 : 0, ipFamily, trueColor == null ? -1 : trueColor ? 1 : 0) : _connectLan(
        h,
        addrPtr,
        port,
        pwPtr,
        rememberPassword ? 1 : 0,
        devPtr,
        viewOnly ? 1 : 0,
      );
      if (id == nullptr) return null;
      try {
        return id.toDartString();
      } finally {
        _freeString(id);
      }
    } finally {
      malloc.free(addrPtr);
      malloc.free(pwPtr);
      malloc.free(devPtr);
    }
  }

  void disconnect(String remoteId) => _callVoidStr(_disconnect, remoteId);
  void cancelConnect(String remoteId) => _callVoidStr(_cancelConnect, remoteId);
  int reconnectSignal() => _handle == null ? -1 : _reconnectSignal(_handle!);

  int renameDevice(String remoteId, String alias) {
    final h = _handle;
    if (h == null) return -1;
    final idPtr = remoteId.toNativeUtf8();
    final aliasPtr = alias.toNativeUtf8();
    try {
      return _renameDevice(h, idPtr, aliasPtr);
    } finally {
      malloc.free(idPtr);
      malloc.free(aliasPtr);
    }
  }

  int deleteDevice(String remoteId) => _callIntStr(_deleteDevice, remoteId);
  int wakeDevice(String wakeMac) => _callIntStr(_wakeDevice, wakeMac);

  void accountLogin(String username, String password, String totp) {
    final h = _handle;
    if (h == null) return;
    final u = username.toNativeUtf8();
    final p = password.toNativeUtf8();
    final t = totp.toNativeUtf8();
    try {
      _accountLogin(h, u, p, t);
    } finally {
      malloc.free(u);
      malloc.free(p);
      malloc.free(t);
    }
  }

  void accountRegister(String inviteCode, String username, String password) {
    final h = _handle;
    if (h == null) return;
    final i = inviteCode.toNativeUtf8();
    final u = username.toNativeUtf8();
    final p = password.toNativeUtf8();
    try {
      _accountRegister(h, i, u, p);
    } finally {
      malloc.free(i);
      malloc.free(u);
      malloc.free(p);
    }
  }

  void accountSync() {
    if (_handle != null) _accountSync(_handle!);
  }

  void accountLogout() {
    if (_handle != null) _accountLogout(_handle!);
  }

  void accountRevokeDevice(String deviceId) =>
      _callVoidStr(_accountRevokeDevice, deviceId);

  int removeTrustedDevice(String publicKey) =>
      _callIntStr(_removeTrustedDevice, publicKey);

  int setTrustedOnly(bool enabled) =>
      _handle == null ? -1 : _setTrustedOnly(_handle!, enabled ? 1 : 0);

  int sessionSetQuality({
    required String remoteId,
    int qualityPreset = -1,
    int targetFps = -1,
    int bitrateCapBps = -1,
    int trueColor = -1,
  }) {
    final h = _handle;
    if (h == null) return -1;
    final idPtr = remoteId.toNativeUtf8();
    try {
      return _sessionSetQuality(
        h,
        idPtr,
        qualityPreset,
        targetFps,
        bitrateCapBps,
        trueColor,
      );
    } finally {
      malloc.free(idPtr);
    }
  }

  int sessionSelectDisplay(String remoteId, int index) =>
      _callSessionInt(_sessionSelectDisplay, remoteId, index);

  int sessionSetWatchOnly(String remoteId, bool watchOnly) =>
      _callSessionInt(_sessionSetWatchOnly, remoteId, watchOnly ? 1 : 0);

  int sessionSetCursorMode(String remoteId, int mode) =>
      _callSessionInt(_sessionSetCursorMode, remoteId, mode);

  int sessionSetAudioMuted(String remoteId, bool muted) =>
      _callSessionInt(_sessionSetAudioMuted, remoteId, muted ? 1 : 0);

  int sessionSetVolume(String remoteId, int percent) =>
      _callSessionInt(_sessionSetVolume, remoteId, percent);

  int sessionSetHostMute(String remoteId, bool muted) =>
      _callSessionInt(_sessionSetHostMute, remoteId, muted ? 1 : 0);

  int sessionSetPrivacy(String remoteId, bool enabled) =>
      _callSessionInt(_sessionSetPrivacy, remoteId, enabled ? 1 : 0);

  int sessionSetSuperScreen(
    String remoteId, {
    required bool enabled,
    int width = 0,
    int height = 0,
    int fps = 0,
  }) {
    final h = _handle;
    final fn = _sessionSetSuperScreen;
    if (h == null || fn == null) return -1;
    final idPtr = remoteId.toNativeUtf8();
    try {
      return fn(h, idPtr, enabled ? 1 : 0, width, height, fps);
    } finally {
      malloc.free(idPtr);
    }
  }

  void sendMouse({
    required String remoteId,
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) {
    final h = _handle;
    if (h == null) return;
    final idPtr = remoteId.toNativeUtf8();
    try {
      _sendMouse(h, idPtr, actionFlag, normX, normY, dx, dy, wheelY);
    } finally {
      malloc.free(idPtr);
    }
  }

  void sendRelativeMouse({
    required String remoteId,
    required double dx,
    required double dy,
  }) {
    final h = _handle;
    final fn = _sendRelativeMouse;
    if (h == null || fn == null) return;
    final idPtr = remoteId.toNativeUtf8();
    try {
      fn(h, idPtr, dx, dy);
    } finally {
      malloc.free(idPtr);
    }
  }

  void sendKey({
    required String remoteId,
    required int keyCode,
    required bool isDown,
  }) {
    final h = _handle;
    if (h == null) return;
    final idPtr = remoteId.toNativeUtf8();
    try {
      _sendKey(h, idPtr, keyCode, isDown ? 1 : 0);
    } finally {
      malloc.free(idPtr);
    }
  }

  void openPermissionSettings(int kind) {
    if (_handle != null) _openPermissionSettings(_handle!, kind);
  }

  int updateSettingsJson(String patchJson) =>
      _callIntStr(_updateSettingsJson, patchJson);

  void dispose() {
    final h = _handle;
    if (h == null) return;
    if (identical(_activeInstance, this)) _activeInstance = null;
    _disposePending = true;
    if (_inFlightInspections > 0) return;
    _handle = null;
    _destroy(h);
  }

  void _callVoidStr(_VoidStrDart fn, String s) {
    final h = _handle;
    if (h == null) return;
    final ptr = s.toNativeUtf8();
    try {
      fn(h, ptr);
    } finally {
      malloc.free(ptr);
    }
  }

  int _callIntStr(_IntStrDart fn, String s) {
    final h = _handle;
    if (h == null) return -1;
    final ptr = s.toNativeUtf8();
    try {
      return fn(h, ptr);
    } finally {
      malloc.free(ptr);
    }
  }

  int _callSessionInt(_SessionStrIntDart fn, String remoteId, int value) {
    final h = _handle;
    if (h == null) return -1;
    final ptr = remoteId.toNativeUtf8();
    try {
      return fn(h, ptr, value);
    } finally {
      malloc.free(ptr);
    }
  }
}

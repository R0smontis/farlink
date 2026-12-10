import 'package:flutter/foundation.dart';

// Order is the optional ABI 2 FarlinkAppLockAction value.
enum AppLockAction { activity, lock, unlock, configure, disable }

enum AppLockResult {
  ok,
  unavailable,
  invalid,
  locked,
  wrongPassword,
  storageError;

  static AppLockResult fromCore(int code) => switch (code) {
    0 => ok,
    -2 => invalid,
    -3 => locked,
    -4 => wrongPassword,
    -5 => storageError,
    _ => unavailable,
  };

  String get errorMessage => switch (this) {
    ok => '',
    unavailable => '当前核心无法执行客户端锁定操作。',
    invalid => '请使用至少 6 个字符、且 UTF-8 编码不超过 256 字节的口令。',
    locked => '请先解锁客户端。',
    wrongPassword => '口令不正确，请重试。',
    storageError => '无法保存客户端锁定设置，已重新读取本机状态。',
  };
}

@immutable
class AppLockState {
  const AppLockState({
    required this.enabled,
    required this.locked,
    required this.idleMinutes,
    required this.lockOnStart,
    required this.storageError,
  });

  static const idleOptions = [5, 15, 30];

  final bool enabled;
  final bool locked;
  final int idleMinutes;
  final bool lockOnStart;
  final bool storageError;

  static AppLockState? fromCore(Object? raw) => switch (raw) {
    {
      'enabled': final bool enabled,
      'locked': final bool locked,
      'idle_minutes': final int idleMinutes,
      'lock_on_start': final bool lockOnStart,
      'storage_error': final bool storageError,
    } when idleOptions.contains(idleMinutes) => AppLockState(
      enabled: enabled,
      locked: locked,
      idleMinutes: idleMinutes,
      lockOnStart: lockOnStart,
      storageError: storageError,
    ),
    _ => null,
  };
}

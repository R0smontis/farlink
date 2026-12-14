// SPDX-License-Identifier: GPL-3.0-only

typedef SessionDisplaySize = ({int width, int height});
typedef SessionDisplayMode = ({SessionDisplaySize size, SessionDisplaySize pixels});
typedef SessionDisplayFollow = ({int slot, String key, SessionDisplaySize mode,
    SessionDisplaySize localSize});

SessionDisplaySize? parseSessionDisplaySize(Object? raw) {
  if (raw is! List || raw.length != 2) return null;
  final width = raw[0];
  final height = raw[1];
  if (width is! int || height is! int || width < 1 || height < 1 ||
      width > 32768 || height > 32768) {
    return null;
  }
  return (width: width, height: height);
}

/// Prefer an exact physical-pixel match. Otherwise use the closest dimensions
/// within the same aspect ratio, allowing a small tolerance for rounded modes.
SessionDisplaySize? closestSessionDisplayMode(
    List<SessionDisplayMode> modes, SessionDisplaySize local) {
  SessionDisplaySize? best;
  int? distance;
  final area = local.width * local.height;
  for (final mode in modes) {
    final pixels = mode.pixels;
    if (pixels == local) return mode.size;
    final cross = pixels.width * local.height - pixels.height * local.width;
    if (cross.abs() * 100 > pixels.height * local.width * 2) continue;
    final delta = (pixels.width * pixels.height - area).abs();
    if (distance != null && delta >= distance) continue;
    distance = delta;
    best = mode.size;
  }
  return best;
}

List<SessionDisplayMode>? parseSessionDisplayModes(Map<String, dynamic> response) {
  final raw = response['modes'];
  final physical = response['pixel_modes'];
  if (raw is! List || raw.length > 256) return null;
  if (physical != null && (physical is! List ||
      (physical.isNotEmpty && physical.length != raw.length))) {
    return null;
  }
  final candidates = <SessionDisplayMode>[];
  final seen = <SessionDisplaySize>{};
  for (var index = 0; index < raw.length; index++) {
    final size = parseSessionDisplaySize(raw[index]);
    final pixels = physical is List && physical.isNotEmpty
        ? parseSessionDisplaySize(physical[index]) : size;
    if (size == null || pixels == null) return null;
    if (seen.add(size)) candidates.add((size: size, pixels: pixels));
  }
  return candidates;
}

/// A capture slot can be reused. Keep the native key and topology revision
/// alongside every action so stale menus cannot target a different screen.
class SessionDisplaySource {
  const SessionDisplaySource(this.id, this.name, this.key, this.isVirtual,
      this.modeKey, this.scalePercent);

  final int id;
  final String name;
  final String? key;
  final bool? isVirtual;
  final String? modeKey;
  final int? scalePercent;

  String get label => '显示屏 ${id + 1}';
}

class SessionDisplays {
  const SessionDisplays._({
    this.binding,
    this.revision,
    this.sources = const [],
    this.received,
    this.pending,
    this.error = '',
    this.canCreateVirtual = false,
    this.ownedVirtualKey,
    this.virtualPending = false,
    this.virtualError = '',
    this.modePending = false,
    this.follow,
    this.followError = '',
  });

  static const unavailable = SessionDisplays._();

  final int? binding;
  final int? revision;
  final List<SessionDisplaySource> sources;
  final int? received;
  final int? pending;
  final String error;
  final bool canCreateVirtual;
  final String? ownedVirtualKey;
  final bool virtualPending;
  final String virtualError;
  final bool modePending;
  final SessionDisplayFollow? follow;
  final String followError;

  bool get available => binding != null && revision != null;
  bool get busy => pending != null || virtualPending || modePending;

  static String? _key(Object? value) => value is String && value.isNotEmpty &&
          value.length <= 1024 && !value.contains('\u0000') ? value : null;

  static SessionDisplays parse(Map<String, dynamic> json) {
    final binding = json['display_binding'];
    final revision = json['display_revision'];
    final raw = json['display_sources'];
    if (binding is! int || binding <= 0 || revision is! int || revision < 0 ||
        raw is! List || raw.length > 32) {
      return unavailable;
    }
    final sources = <SessionDisplaySource>[];
    final ids = <int>{};
    for (final row in raw) {
      if (row is! Map) return unavailable;
      final id = row['display_id'];
      final name = row['name'];
      final key = _key(row['display_key']);
      final modeKey = _key(row['mode_key']);
      final kind = row['is_virtual'];
      final scale = row['scale_percent'];
      if (id is! int || id < 0 || id >= 32 || !ids.add(id) || name is! String ||
          (row['display_key'] != null && key == null) ||
          (row['mode_key'] != null && modeKey == null) ||
          (kind != null && kind is! bool)) {
        return unavailable;
      }
      sources.add(SessionDisplaySource(id, name, key, kind as bool?, modeKey,
          scale is int && scale >= 25 && scale <= 500 ? scale : null));
    }
    final received = json['received_display'];
    final pending = json['pending_display'];
    SessionDisplayFollow? follow;
    if (json['follow_display'] case final Map value) {
      final slot = value['display_id'];
      final key = _key(value['display_key']);
      final mode = parseSessionDisplaySize(value['mode']);
      final localSize = parseSessionDisplaySize(value['local_size']);
      if (slot is int && key != null && mode != null && localSize != null &&
          sources.any((source) => source.id == slot && source.modeKey == key)) {
        follow = (slot: slot, key: key, mode: mode, localSize: localSize);
      }
    }
    return SessionDisplays._(
      binding: binding, revision: revision, sources: List.unmodifiable(sources),
      received: received is int && ids.contains(received) ? received : null,
      pending: pending is int && pending >= 0 && pending < 32 ? pending : null,
      error: json['display_selection_error'] is String ? json['display_selection_error'] as String : '',
      canCreateVirtual: json['can_create_virtual_display'] == true,
      ownedVirtualKey: _key(json['owned_virtual_key']),
      virtualPending: json['virtual_display_pending'] == true,
      virtualError: json['virtual_display_error'] is String ? json['virtual_display_error'] as String : '',
      modePending: json['display_mode_pending'] == true,
      follow: follow,
      followError: json['display_follow_error'] is String ? json['display_follow_error'] as String : '',
    );
  }

  SessionDisplaySource? byId(int? id) {
    for (final source in sources) {
      if (source.id == id) return source;
    }
    return null;
  }

  SessionDisplaySource? get active => byId(received);

  String get activeLabel {
    final source = active;
    if (source == null) return '显示画面';
    return source.isVirtual == true ? '${source.label}（虚拟）' : source.label;
  }

  Map<String, dynamic> target(SessionDisplaySource source, String key) => {
    'display_binding': binding,
    'display_revision': revision,
    'display_id': source.id,
    'display_key': key,
  };

  Map<String, dynamic>? readModes(SessionDisplaySource source,
      Map<String, dynamic>? Function(Map<String, dynamic>) read) {
    final key = source.modeKey;
    if (key == null) return const {'ok': false, 'error': 'display_unavailable'};
    final identity = target(source, key);
    final response = read({'op': 'display_modes', ...identity});
    if (response?['ok'] == true &&
        identity.entries.any((entry) => response![entry.key] != entry.value)) {
      return const {'ok': false, 'error': 'display_replaced'};
    }
    return response;
  }

  static Map<String, dynamic> followDimensions(SessionDisplaySize mode, SessionDisplaySize local) => {
    'width': mode.width,
    'height': mode.height,
    'local_width': local.width,
    'local_height': local.height,
  };

  SessionDisplaySource? get next {
    if (busy || sources.length < 2) return null;
    final start = sources.indexWhere((s) => s.id == received);
    for (var offset = 1; offset <= sources.length; offset++) {
      final candidate = sources[(start + offset) % sources.length];
      if (candidate.key != null && candidate.id != received) return candidate;
    }
    return null;
  }
}

String sessionDisplayActionError(Object? code) => switch (code) {
  'session_not_allowed' || 'session_not_connected' => '需要处于可操作的已连接会话',
  'display_replaced' => '会话或显示屏已变更，请重新选择',
  'display_busy' => '正在等待被控端确认',
  'display_unavailable' => '被控端未提供此显示屏的分辨率列表',
  'display_rejected' => '被控端未能切换显示屏',
  'display_unconfirmed' => '未确认切换后的画面',
  'invalid_display_mode' => '被控端不支持该分辨率',
  'invalid_display_scale' => '被控端不支持该显示缩放',
  'local_display_unavailable' => '无法读取主控窗口所在屏幕的物理像素尺寸',
  'display_follow_rejected' => '被控端未能匹配当前主控屏幕的分辨率',
  'display_follow_unconfirmed' => '被控端未确认跟随当前主控屏幕',
  'display_restore_rejected' => '被控端未能恢复原分辨率',
  'display_restore_unconfirmed' => '被控端未确认恢复原分辨率',
  'no_matching_display_mode' => '被控端没有与当前主控屏幕匹配的分辨率',
  'virtual_unavailable' => '当前会话不能创建或销毁虚拟屏幕',
  'virtual_rejected' => '被控端未能完成虚拟屏幕操作',
  'virtual_unconfirmed' => '被控端未确认虚拟屏幕操作',
  'send_failed' => '无法将请求发送给被控端',
  null || 'unsupported' => '当前客户端不支持此功能',
  _ => '显示操作失败',
};

class SessionSuperScreenState {
  const SessionSuperScreenState({
    this.supported = false,
    this.enabled = false,
    this.pending = false,
    this.driver = '',
    this.width = 0,
    this.height = 0,
    this.fps = 0,
    this.error = '',
  });

  static const SessionSuperScreenState unsupported = SessionSuperScreenState();

  factory SessionSuperScreenState.fromJson(Object? raw) {
    if (raw is! Map) return unsupported;
    return SessionSuperScreenState(
      supported: raw['supported'] == true,
      enabled: raw['enabled'] == true,
      pending: raw['pending'] == true,
      driver: raw['driver'] is String ? raw['driver'] as String : '',
      width: (raw['width'] as num?)?.toInt() ?? 0,
      height: (raw['height'] as num?)?.toInt() ?? 0,
      fps: (raw['fps'] as num?)?.toInt() ?? 0,
      error: raw['error'] is String ? raw['error'] as String : '',
    );
  }

  final bool supported;
  final bool enabled;
  final bool pending;
  final String driver;
  final int width;
  final int height;
  final int fps;
  final String error;

  SessionSuperScreenState copyWith({
    bool? supported,
    bool? enabled,
    bool? pending,
    String? driver,
    int? width,
    int? height,
    int? fps,
    String? error,
  }) => SessionSuperScreenState(
    supported: supported ?? this.supported,
    enabled: enabled ?? this.enabled,
    pending: pending ?? this.pending,
    driver: driver ?? this.driver,
    width: width ?? this.width,
    height: height ?? this.height,
    fps: fps ?? this.fps,
    error: error ?? this.error,
  );

  @override
  bool operator ==(Object other) =>
      other is SessionSuperScreenState &&
      other.supported == supported &&
      other.enabled == enabled &&
      other.pending == pending &&
      other.driver == driver &&
      other.width == width &&
      other.height == height &&
      other.fps == fps &&
      other.error == error;

  @override
  int get hashCode =>
      Object.hash(supported, enabled, pending, driver, width, height, fps, error);
}

String sessionSuperScreenError(Object? code) => switch (code) {
  '' || null => '',
  'super_screen_driver_missing' || 'usbmmidd_package_missing' =>
    '被控端未检测到虚拟显示器驱动（支持 MttVDD / SudoVDA / Parsec VDD / usbmmidd）',
  'super_screen_elevation_required' => '被控端需要管理员权限或后台服务才能切换超级屏',
  'super_screen_virtual_display_failed' => '虚拟显示器启动或设置分辨率失败，已保持原显示器',
  'super_screen_topology_switch_failed' => '切换物理显示器拓扑失败，已自动恢复原显示器',
  'super_screen_restore_failed' => '恢复物理显示器时出现异常，请检查被控端显示设置',
  'super_screen_busy' => '超级屏正在切换中，请稍候',
  'super_screen_unsupported' || 'unsupported' => '当前被控端暂不支持超级屏',
  'session_not_connected' || 'session_not_allowed' => '需要处于可操作的已连接会话',
  final String other => '超级屏切换失败（$other）',
  _ => '超级屏切换失败',
};

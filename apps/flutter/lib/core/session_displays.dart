// SPDX-License-Identifier: GPL-3.0-only

typedef SessionDisplaySize = ({int width, int height});
typedef SessionVirtualMode = ({int width, int height, int hz});

extension VirtualModeDescription on SessionVirtualMode {
  List<int> get values => [width, height, hz];
  String get label => '$width × $height · $hz Hz';
}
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
      this.modeKey, this.scalePercent, [this.refreshHz, this.nativeSize]);

  final int id;
  final String name;
  final String? key;
  final bool? isVirtual;
  final String? modeKey;
  final int? scalePercent;
  final int? refreshHz;
  final SessionDisplaySize? nativeSize;

  String get label => '显示屏 ${id + 1}';

  static final _genericWinDisplayPattern =
      RegExp(r'^(?:\\\\\.\\)?DISPLAY\d+$', caseSensitive: false);

  /// Human-friendly monitor name when the host reports a real hardware/virtual
  /// name (filtering out raw GDI `\\.\DISPLAY1` identifiers).
  String get friendlyName {
    final trimmed = name.trim();
    if (trimmed.isEmpty || _genericWinDisplayPattern.hasMatch(trimmed)) {
      return '';
    }
    return trimmed;
  }

  /// Concise label for top-bar pills and menus.
  String get displayTitle {
    final friendly = friendlyName;
    if (friendly.isEmpty) {
      return isVirtual == true ? '$label（虚拟）' : label;
    }
    return isVirtual == true ? '$friendly（虚拟）' : friendly;
  }

  String get topBarLabel {
    final friendly = friendlyName;
    if (friendly.isEmpty) {
      return isVirtual == true ? '虚拟屏 ${id + 1}' : '屏${id + 1}';
    }
    final short =
        friendly.length > 14 ? '${friendly.substring(0, 13)}…' : friendly;
    return '${id + 1}·$short';
  }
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
    this.virtualLimit = maxVirtualDisplays,
    this.virtualModes = const [],
    this.nativeVirtualMode = false,
    this.ownedVirtualKey,
    this.ownedVirtualKeys = const [],
    this.virtualPending = false,
    this.virtualError = '',
    this.modePending = false,
    this.follow,
    this.followError = '',
  });

  static const unavailable = SessionDisplays._();

  static const int maxVirtualDisplays = 4;

  final int? binding;
  final int? revision;
  final List<SessionDisplaySource> sources;
  final int? received;
  final int? pending;
  final String error;
  final bool canCreateVirtual;
  final int virtualLimit;
  final List<SessionVirtualMode> virtualModes;
  final bool nativeVirtualMode;

  bool showingVirtual(int selected) {
    final slot = received ?? selected;
    bool owned(String? key) =>
        key != null && key.isNotEmpty && (ownedVirtualKeys.contains(key) || key == ownedVirtualKey);
    return sources.any((s) => s.id == slot &&
        (s.isVirtual == true || owned(s.key) || owned(s.modeKey)));
  }

  // The caller removes hardware cutouts before landscape normalization.
  // Keyboard, app zoom and transient bars never affect this mode.
  SessionVirtualMode? panelMode(int width, int height, int fps, String host, {int? panelHz}) {
    if (!nativeVirtualMode || (host != 'windows' && host != 'macos')) return null;
    final w = (width >= height ? width : height) & ~1;
    final h = (width >= height ? height : width) & ~1;
    if (w < 800 || h < 600 || w > 5120 || h > 2880 || w > 3 * h) return null;
    // Automatic connection starts with the relay profile, often 30 fps.
    // Never freeze a physical panel's timing to that temporary video cap.
    final requested = fps >= 30 && fps <= 144 ? fps : 60;
    final maxHz = panelHz != null && panelHz >= 30 && panelHz <= 1000
        ? panelHz
        : requested.clamp(60, 144);
    // Some panels report the nominal 120 Hz mode as 119.x Hz.
    final nominal = switch (maxHz) {
      59 || 89 || 119 || 143 => maxHz + 1,
      _ => maxHz,
    };
    var hz = nominal.clamp(60, requested > 120 ? requested : 120);
    if (host == 'macos') hz = hz >= 90 ? 120 : 60;
    return (width: w, height: h, hz: hz);
  }
  final String? ownedVirtualKey;
  final List<String> ownedVirtualKeys;
  final bool virtualPending;
  final String virtualError;
  final bool modePending;
  final SessionDisplayFollow? follow;
  final String followError;

  bool get available => binding != null && revision != null;
  bool get busy => pending != null || virtualPending || modePending;
  bool get hasOwnedVirtual =>
      ownedVirtualKeys.isNotEmpty || ownedVirtualKey != null;
  bool get hasAnyVirtual =>
      hasOwnedVirtual || sources.any((source) => source.isVirtual == true);
  bool get canCreateMoreVirtual =>
      canCreateVirtual && ownedVirtualKeys.length < virtualLimit;

  String get createVirtualLabel => ownedVirtualKeys.isEmpty
      ? '创建虚拟屏幕'
      : '新增虚拟屏幕（${ownedVirtualKeys.length}/$virtualLimit）';

  String removeVirtualLabel(int index) {
    if (ownedVirtualKeys.length == 1) return '移除会话虚拟屏幕';
    final key = ownedVirtualKeys[index];
    final source = sources.where((s) => s.key == key || s.modeKey == key).firstOrNull;
    return source == null ? '移除虚拟屏幕 #${index + 1}' : '移除${source.label}（虚拟）';
  }

  static int _limit(Map<String, dynamic> json, [int previous = maxVirtualDisplays]) {
    final limit = json['virtual_display_limit'];
    if (limit is int && limit > 0 && limit <= maxVirtualDisplays) return limit;
    // Hosts before mode negotiation had only one Mac session output.
    return json['platform'] == 'macos' ? 1 : previous;
  }

  static List<SessionVirtualMode> _modes(Object? raw) {
    if (raw is! List || raw.length > 32) return const [];
    final modes = <SessionVirtualMode>{};
    for (final value in raw) {
      if (value case [final int width, final int height, final int hz]) {
        if (width > 0 && width <= 32768 && height > 0 && height <= 32768 &&
            hz > 0 && hz <= 1000) {
          modes.add((width: width, height: height, hz: hz));
        }
      }
    }
    return List.unmodifiable(modes);
  }

  static String? _key(Object? value) => value is String && value.isNotEmpty &&
          value.length <= 1024 && !value.contains('\u0000') ? value : null;

  static List<String> _keys(Object? value, String? primary) {
    final out = <String>[];
    if (value is List) {
      for (final item in value) {
        final k = _key(item);
        if (k != null && !out.contains(k)) out.add(k);
      }
    }
    if (primary != null && !out.contains(primary)) out.insert(0, primary);
    return List.unmodifiable(out);
  }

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
      final refresh = row['refresh_hz'];
      if (id is! int || id < 0 || id >= 32 || !ids.add(id) || name is! String ||
          (row['display_key'] != null && key == null) ||
          (row['mode_key'] != null && modeKey == null) ||
          (kind != null && kind is! bool)) {
        return unavailable;
      }
      sources.add(SessionDisplaySource(id, name, key, kind as bool?, modeKey,
          scale is int && scale >= 25 && scale <= 500 ? scale : null,
          refresh is int && refresh >= 24 && refresh <= 1000 ? refresh : null,
          parseSessionDisplaySize(row['current_pixels']) ??
              parseSessionDisplaySize(row['current_mode'])));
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
    final primaryVirtual = _key(json['owned_virtual_key']);
    final ownedKeys = _keys(json['owned_virtual_keys'], primaryVirtual);
    return SessionDisplays._(
      binding: binding, revision: revision, sources: List.unmodifiable(sources),
      received: received is int && ids.contains(received) ? received : null,
      pending: pending is int && pending >= 0 && pending < 32 ? pending : null,
      error: json['display_selection_error'] is String ? json['display_selection_error'] as String : '',
      canCreateVirtual: json['can_create_virtual_display'] == true,
      virtualLimit: _limit(json),
      virtualModes: _modes(json['virtual_display_modes']),
      nativeVirtualMode: json['supports_native_virtual_mode'] == true,
      ownedVirtualKey: ownedKeys.isNotEmpty ? ownedKeys.first : primaryVirtual,
      ownedVirtualKeys: ownedKeys,
      virtualPending: json['virtual_display_pending'] == true,
      virtualError: json['virtual_display_error'] is String ? json['virtual_display_error'] as String : '',
      modePending: json['display_mode_pending'] == true,
      follow: follow,
      followError: json['display_follow_error'] is String ? json['display_follow_error'] as String : '',
    );
  }

  /// Parses mobile-bridge capability payloads where native `display_binding` /
  /// `display_revision` are not managed by `farlink_core`.
  static SessionDisplays mergeMobile(
      SessionDisplays previous, Map<String, dynamic> json, int selectedId) {
    final raw = json['display_sources'];
    var sources = previous.sources;
    if (raw is List) {
      final parsed = <SessionDisplaySource>[];
      for (var i = 0; i < raw.length && i < 32; i++) {
        final row = raw[i];
        if (row is! Map) continue;
        final id = (row['display_id'] as num?)?.toInt() ?? i;
        final name = row['name'] is String ? row['name'] as String : '';
        final key = _key(row['display_key']);
        final modeKey = _key(row['mode_key']);
        final kind = row['is_virtual'] is bool ? row['is_virtual'] as bool : null;
        final scale = (row['scale_percent'] as num?)?.toInt();
        parsed.add(SessionDisplaySource(
          id,
          name,
          key,
          kind,
          modeKey,
          scale != null && scale >= 25 && scale <= 500 ? scale : null,
          (row['refresh_hz'] as num?)?.toInt(),
          parseSessionDisplaySize(row['current_pixels']) ??
              parseSessionDisplaySize(row['current_mode']),
        ));
      }
      sources = List.unmodifiable(parsed);
    }
    final primaryVirtual = json.containsKey('owned_virtual_key')
        ? _key(json['owned_virtual_key'])
        : previous.ownedVirtualKey;
    final ownedKeys = json.containsKey('owned_virtual_keys') ||
            json.containsKey('owned_virtual_key')
        ? _keys(json['owned_virtual_keys'], primaryVirtual)
        : previous.ownedVirtualKeys;
    return SessionDisplays._(
      binding: previous.binding ?? 1,
      revision: (previous.revision ?? 0) + 1,
      sources: sources,
      received: selectedId,
      virtualLimit: _limit(json, previous.virtualLimit),
      nativeVirtualMode: json.containsKey('supports_native_virtual_mode')
          ? json['supports_native_virtual_mode'] == true
          : previous.nativeVirtualMode,
      virtualModes: json.containsKey('virtual_display_modes')
          ? _modes(json['virtual_display_modes']) : previous.virtualModes,
      canCreateVirtual: json.containsKey('can_create_virtual_display')
          ? json['can_create_virtual_display'] == true
          : previous.canCreateVirtual,
      ownedVirtualKey: ownedKeys.isNotEmpty ? ownedKeys.first : primaryVirtual,
      ownedVirtualKeys: ownedKeys,
      virtualPending: json.containsKey('virtual_display_pending')
          ? json['virtual_display_pending'] == true
          : previous.virtualPending,
      virtualError: json['virtual_display_error'] is String
          ? json['virtual_display_error'] as String
          : previous.virtualError,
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
    return source.displayTitle;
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

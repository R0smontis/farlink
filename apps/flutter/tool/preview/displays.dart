import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/session_displays.dart';

class _Display {
  _Display(this.id, this.name, this.mode, {this.virtual = false});
  final int id;
  final String name;
  final bool virtual;
  SessionVirtualMode mode;
  int scale = 100;
  String get key => 'preview-$id';

  Map<String, dynamic> get row => {
    'display_id': id,
    'name': name,
    'display_key': key,
    'mode_key': key,
    'is_virtual': virtual,
    'scale_percent': scale,
    'refresh_hz': mode.hz,
    'current_pixels': [mode.width, mode.height],
  };
}

/// Device-side state used by the same display menu and display tabs as a call.
class PreviewDisplays {
  final _screens = [
    _Display(0, 'Studio 4K', (width: 3840, height: 2160, hz: 120)),
    _Display(1, 'ProArt', (width: 2560, height: 1440, hz: 144)),
  ];
  final _ports = <int, int>{};
  int _selected = 0;
  int _revision = 1;
  _Display get _active => _screens.firstWhere((s) => s.id == _selected);

  RemoteSessionState apply(RemoteSessionState s) {
    final selected = _active;
    final screens = SessionDisplays.parse({
      'display_binding': 1,
      'display_revision': _revision,
      'received_display': _selected,
      'display_sources': [for (final d in _screens) d.row],
      'can_create_virtual_display': true,
      'virtual_display_limit': 4,
      'virtual_display_modes': [
        for (final (w, h) in [(1920, 1080), (2560, 1440), (3840, 2160)])
          for (final hz in [60, 120]) [w, h, hz],
      ],
      'owned_virtual_keys': [
        for (final d in _screens)
          if (d.virtual) d.key,
      ],
    });
    return s.copyWith(
      displays: screens,
      displayCount: _screens.length,
      selectedDisplay: selected.id,
      width: selected.mode.width,
      height: selected.mode.height,
    );
  }

  Map<String, dynamic> handle(
    Map<String, dynamic> request,
    void Function() changed,
  ) {
    final op = request['op'];
    final active = _active;
    final mode = active.mode;
    switch (op) {
      case 'ports':
        return {
          'ok': true,
          'admitted': true,
          'active_connections': 0,
          'rules': [
            for (final entry in _ports.entries)
              {'local_port': entry.key, 'remote_port': entry.value},
          ],
        };
      case 'add_port':
        _ports[request['local_port'] as int] = request['remote_port'] as int;
        return {'ok': true};
      case 'remove_port':
        _ports.remove(request['local_port']);
        return {'ok': true};
      case 'display_modes':
        return {
          ...request,
          'ok': true,
          'pending': false,
          'failed': false,
          'current': [mode.width, mode.height],
          'modes': [
            [1920, 1080],
            [2560, 1440],
            [3840, 2160],
          ],
          'scale_percent': active.scale,
          'scales': [100, 125, 150, 175, 200],
          'refresh_hz': mode.hz,
          'refresh_rates': [60, 90, 120, 144],
        };
      case 'set_display_mode':
        active.mode = (
          width: request['width'] as int,
          height: request['height'] as int,
          hz: mode.hz,
        );
      case 'set_display_refresh':
        active.mode = (
          width: mode.width,
          height: mode.height,
          hz: request['refresh_hz'] as int,
        );
      case 'set_display_scale':
        active.scale = request['scale_percent'] as int;
      case 'select_display_source':
        final id = request['display_id'] as int;
        if (!_screens.any((d) => d.id == id)) {
          return {'ok': false, 'error': 'display_replaced'};
        }
        _selected = id;
      case 'create_virtual_display':
        if (_screens.length >= 6) {
          return {'ok': false, 'error': 'virtual_unavailable'};
        }
        final values =
            (request['mode'] as List?)?.cast<int>() ?? [1920, 1080, 60];
        var id = 2;
        while (_screens.any((s) => s.id == id)) {
          id++;
        }
        _screens.add(
          _Display(id, '虚拟屏 ${id - 1}', (
            width: values[0],
            height: values[1],
            hz: values[2],
          ), virtual: true),
        );
        _selected = id;
      case 'release_virtual_display':
        _screens.removeWhere(
          (d) => d.virtual && d.key == request['display_key'],
        );
        if (!_screens.any((s) => s.id == _selected)) _selected = 0;
      default:
        return {'ok': false, 'error': 'unsupported'};
    }
    _revision++;
    changed();
    return {'ok': true};
  }
}

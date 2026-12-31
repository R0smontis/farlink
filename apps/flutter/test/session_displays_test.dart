import 'package:flutter_test/flutter_test.dart';

import 'package:farlink_app/core/session_displays.dart';

void main() {
  final rows = [
    {'display_id': 0, 'name': 'Internal', 'display_key': 'internal', 'is_virtual': false},
    {'display_id': 3, 'name': 'Unbound'},
    {'display_id': 7, 'name': 'Virtual', 'display_key': 'virtual', 'is_virtual': true},
  ];

  const binding = {'display_binding': 2, 'display_revision': 1};
  test('a wireless output can be identified by its owned mode key', () {
    final displays = SessionDisplays.parse({
      ...binding,
      'owned_virtual_keys': ['tablet'],
      'display_sources': [
        {'display_id': 0, 'name': 'Main'},
        {'display_id': 2, 'name': 'Virtual', 'mode_key': 'tablet'},
      ],
    });
    expect(displays.showingVirtual(2), isTrue);
    expect(displays.showingVirtual(0), isFalse);
  });


  test('mobile panel pixels are landscape, even, bounded and negotiated', () {
    final displays = SessionDisplays.parse({
      ...binding,
      'display_sources': rows,
      'can_create_virtual_display': true,
      'supports_native_virtual_mode': true,
    });
    expect(displays.panelMode(1440, 3200, 120, 'windows')?.values, [3200, 1440, 120]);
    expect(displays.panelMode(3200, 2136, 144, 'windows')?.values, [3200, 2136, 144]);
    expect(displays.panelMode(2556, 1179, 90, 'macos')?.values, [2556, 1178, 120]);
    expect(displays.panelMode(3200, 2136, 30, 'macos', panelHz: 144)?.values, [3200, 2136, 120]);
    expect(displays.panelMode(3200, 2136, 120, 'macos', panelHz: 60)?.hz, 60);
    expect(displays.panelMode(3200, 2136, 30, 'macos')?.hz, 60);
    expect(displays.panelMode(3200, 2136, 30, 'windows', panelHz: 144)?.hz, 120);
    expect(displays.panelMode(3200, 2136, 144, 'windows', panelHz: 144)?.hz, 144);
    expect(displays.panelMode(3200, 2136, 30, 'windows', panelHz: 119)?.hz, 120);
    expect(displays.panelMode(3200, 2136, 30, 'windows', panelHz: 59)?.hz, 60);
    expect(displays.panelMode(3200, 2136, 30, 'macos', panelHz: 89)?.hz, 120);
    expect(displays.panelMode(0, 0, 0, 'windows'), isNull);
    expect(displays.panelMode(8192, 4096, 120, 'windows'), isNull);
    expect(SessionDisplays.unavailable.panelMode(1440, 3200, 120, 'windows'), isNull);
  });

  test('Mac host capabilities survive partial updates and keep native slot numbers', () {
    final json = {
      ...binding, 'platform': 'macos', 'can_create_virtual_display': true,
      'display_sources': rows, 'owned_virtual_keys': ['missing', 'virtual'],
      'virtual_display_limit': 3,
      'virtual_display_modes': [[1920, 1080, 60], [3840, 2160, 120], [3840, 2160, 120],
        [1, 0, 60], [2048, 1200, 0], [0], ['1', '2', '3']],
    };
    final desktop = SessionDisplays.parse(json);
    final mobile = SessionDisplays.mergeMobile(SessionDisplays.unavailable, json, 7);
    for (final displays in [desktop, mobile]) {
      expect(displays.virtualLimit, 3);
      expect(displays.canCreateMoreVirtual, isTrue);
      expect(displays.removeVirtualLabel(1), '移除显示屏 8（虚拟）');
      expect(displays.virtualModes.map((m) => m.values), [[1920, 1080, 60], [3840, 2160, 120]]);
    }
    final updated = SessionDisplays.mergeMobile(mobile,
        {'owned_virtual_keys': ['missing', 'virtual', 'new']}, 7);
    expect(updated.virtualModes, desktop.virtualModes);
    expect(updated.canCreateMoreVirtual, isFalse);
    expect(SessionDisplays.parse({...json, 'virtual_display_limit': 50}).virtualLimit, 1);
  });

  test('cycles actual keyed slots rather than a display count or saved preference', () {
    SessionDisplays parse(int received, {int? pending}) => SessionDisplays.parse({
      ...binding,
      'display_sources': rows, 'selected_display': 3, 'received_display': received,
      'pending_display': pending,
    });
    expect(parse(0).next?.id, 7);
    expect(parse(7).next?.id, 0);
    expect(parse(0, pending: 7).next, isNull);
    expect(parse(2).received, isNull);
    expect(parse(2).byId(3)?.isVirtual, isNull);
  });

  test('ambiguous native identity and legacy rows cannot authorize an action', () {
    expect(SessionDisplays.parse({'display_count': 2}).next, isNull);
    expect(SessionDisplays.parse({...binding, 'display_sources': [...rows, rows.first]}).sources, isEmpty);
    expect(SessionDisplays.parse({...binding, 'display_sources': rows, 'selected_display': 7}).received, isNull);
    expect(SessionDisplays.parse({...binding, 'display_sources': rows, 'pending_display': 6}).next, isNull);
  });

  test('ownership uses the host key even if native removal is unconfirmed', () {
    final removing = SessionDisplays.parse({
      ...binding, 'display_sources': [rows.first], 'received_display': 7,
      'owned_virtual_key': 'virtual', 'virtual_display_pending': true,
    });
    expect(removing.ownedVirtualKey, 'virtual');
    expect(removing.active, isNull);
    expect(removing.busy, isTrue);
    expect(SessionDisplays.parse({
      ...binding, 'display_sources': rows, 'owns_virtual_display': true,
    }).ownedVirtualKey, isNull);
  });
}

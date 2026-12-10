import 'package:flutter_test/flutter_test.dart';

import 'package:farlink_app/core/session_displays.dart';

void main() {
  final rows = [
    {'display_id': 0, 'name': 'Internal', 'display_key': 'internal', 'is_virtual': false},
    {'display_id': 3, 'name': 'Unbound'},
    {'display_id': 7, 'name': 'Virtual', 'display_key': 'virtual', 'is_virtual': true},
  ];

  const binding = {'display_binding': 2, 'display_revision': 1};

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

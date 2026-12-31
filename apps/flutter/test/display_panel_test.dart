import 'package:farlink_app/core/display_panel.dart';
import 'package:farlink_app/core/session_displays.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  final displays = SessionDisplays.mergeMobile(SessionDisplays.unavailable, {
    'supports_native_virtual_mode': true,
  }, 0);
  const landscape = Size(3200, 1440);
  const portrait = Size(1440, 3200);
  DisplayPanel measure(Size size, List<Rect> holes, {EdgeInsets? safe}) =>
      DisplayPanel.measure(
        panel: portrait,
        view: size,
        ratio: 4,
        cutouts: holes,
        iosSafe: safe,
      );

  test(
    '15S Pro removes the same 169 physical pixels before and after rotation',
    () {
      const dpr = 3.75;
      final upright = DisplayPanel.measure(
        panel: portrait,
        view: portrait,
        ratio: dpr,
        cutouts: const [Rect.fromLTRB(680 / dpr, 0, 761 / dpr, 169 / dpr)],
      );
      final rotated = DisplayPanel.measure(
        panel: portrait,
        view: landscape,
        ratio: dpr,
        cutouts: const [Rect.fromLTRB(0, 679 / dpr, 169 / dpr, 760 / dpr)],
      );
      expect(upright.padding, const EdgeInsets.only(top: 169 / dpr));
      expect(rotated.padding, const EdgeInsets.only(left: 169 / dpr));
      expect(upright.size.height, 3031);
      expect(rotated.size.width, 3031);
      for (final p in [upright, rotated]) {
        expect(
          displays.panelMode(p.size.width, p.size.height, 120, 'windows'),
          (width: 3030, height: 1440, hz: 120),
        );
      }
    },
  );
  test('Pad 7S Pro retains the whole unobstructed panel', () {
    final tablet = DisplayPanel.measure(
      panel: const Size(2136, 3200),
      view: const Size(3200, 2136),
      ratio: 2.5,
      cutouts: const [],
    );
    expect(tablet.padding, EdgeInsets.zero);
    expect(
      displays.panelMode(tablet.size.width, tablet.size.height, 120, 'macos'),
      (width: 3200, height: 2136, hz: 120),
    );
  });
  test('cutouts rotate with hardware, multiple holes share one strip', () {
    final a = measure(portrait, const [Rect.fromLTWH(175, 4, 10, 16)]);
    final b = measure(landscape, const [
      Rect.fromLTWH(4, 175, 16, 10),
      Rect.fromLTWH(2, 202, 11, 6),
    ]);
    final c = measure(landscape, const [Rect.fromLTWH(780, 100, 20, 30)]);
    expect(b.padding, const EdgeInsets.only(left: 20));
    expect(c.padding, const EdgeInsets.only(right: 20));
    for (final panel in [a, b, c]) {
      expect(
        displays.panelMode(panel.size.width, panel.size.height, 120, 'windows'),
        (width: 3120, height: 1440, hz: 120),
      );
    }
  });
  test('obstructions round outward and encoded mode is even', () {
    final panel = measure(landscape, const [Rect.fromLTRB(0, 90, 20.1, 120)]);
    expect(panel.size.width, 3119);
    expect(
      displays
          .panelMode(panel.size.width, panel.size.height, 120, 'windows')
          ?.width,
      3118,
    );
  });
  test(
    'unobstructed screen, home indicator and interior feature preserve mode',
    () {
      expect(
        measure(landscape, const [
          Rect.fromLTWH(400, 10, 5, 340),
        ], safe: const EdgeInsets.only(bottom: 21)).size,
        (width: 3200, height: 1440),
      );
      expect(
        measure(
          portrait,
          [],
          safe: const EdgeInsets.only(top: 24, bottom: 20),
        ).size.height,
        3200,
      );
    },
  );
  test(
    'iOS camera safe margins match before and after landscape transition',
    () {
      final a = measure(
        portrait,
        [],
        safe: const EdgeInsets.only(top: 47, bottom: 34),
      );
      final b = measure(
        landscape,
        [],
        safe: const EdgeInsets.only(left: 47, right: 47, bottom: 21),
      );
      expect(a.size.height, b.size.width);
      expect(b.size.height, 1440);
    },
  );
  test('only the actual virtual stream uses the panel layout', () {
    const sources = [
      {'display_id': 0, 'is_virtual': false, 'display_key': 'screen-a'},
      {'display_id': 1, 'is_virtual': true, 'display_key': 'screen-b'},
    ];
    final d = SessionDisplays.mergeMobile(SessionDisplays.unavailable, {
      'display_sources': sources,
    }, 0);
    expect(d.showingVirtual(1), isFalse);
    final active = SessionDisplays.mergeMobile(d, {}, 1);
    expect(active.showingVirtual(0), isTrue);
    expect(active.showingVirtual(1), isTrue);
  });
}

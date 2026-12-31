import 'dart:typed_data';

import 'package:farlink_app/core/mobile_cursor.dart';
import 'package:farlink_app/ui/session/mobile_cursor_overlay.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

Uint8List packet(
  int seq, {
  int? shape,
  int slot = 2,
  bool visible = true,
  int x = 65535,
  int y = 32768,
  bool update = true,
}) {
  final result = Uint8List(shape == null ? 16 : 28);
  result.setAll(0, [70, 67, 1, shape == null ? 0 : 1]);
  result[8] = slot;
  result[9] = visible ? 1 : 0;
  if (shape != null) {
    result[14] = shape;
    result[15] = update ? 1 : 0;
  }
  ByteData.sublistView(result)
    ..setUint32(4, seq, Endian.little)
    ..setUint16(10, x, Endian.little)
    ..setUint16(12, y, Endian.little);
  return result;
}

void main() {
  test(
    'new artwork may arrive after motion and must not rewind the pointer',
    () {
      final cursor = MobileCursor();
      addTearDown(cursor.dispose);
      cursor.receive(packet(12), 2);
      cursor.receive(packet(11, shape: 7, x: 0), 2);
      cursor.receive(packet(10, shape: 6, x: 0), 2);
      expect(cursor.shape, 7);
      expect(cursor.point.dx, 1);
      expect(cursor.point.dy, closeTo(.5, .00002));
      cursor.receive(packet(13, shape: 3, update: false, x: 1), 2);
      expect(cursor.shape, 3);
      expect(cursor.point.dx, 1);
      cursor.receive(packet(14, visible: false), 2);
      cursor.receive(packet(12), 2);
      expect(cursor.visible, isFalse);
    },
  );
  test(
    'sequence wrap, display change, malformed packets and session reset',
    () {
      final cursor = MobileCursor();
      addTearDown(cursor.dispose);
      cursor.receive(packet(0xffffffff, x: 3), 2);
      cursor.receive(packet(0), 2);
      expect(cursor.point.dx, 1);
      cursor.receive(packet(1, slot: 3, visible: false), 2);
      cursor.receive(packet(1, shape: 7, visible: false)..[16] = 255, 2);
      cursor.receive(Uint8List(0), 2);
      cursor.receive(packet(1, visible: false)..[3] = 1, 2);
      expect(cursor.visible, isTrue);
      cursor.receive(packet(1, slot: 255, shape: 1, visible: false), 2);
      expect(cursor.visible, isFalse);
      cursor.receive(packet(0, slot: 3, x: 0), 3);
      expect(cursor.visible, isTrue);
      expect(cursor.point.dx, 0);
      cursor.reset();
      expect(cursor.visible, isFalse);
      expect(cursor.shape, 0);
    },
  );
  testWidgets(
    'motion repaints the only sprite without rebuilding video or taking input',
    (tester) async {
      final cursor = MobileCursor();
      var builds = 0, hits = 0;
      await tester.pumpWidget(
        Directionality(
          textDirection: TextDirection.ltr,
          child: GestureDetector(
            behavior: HitTestBehavior.opaque,
            onTap: () => hits++,
            child: Stack(
              fit: StackFit.expand,
              children: [
                Builder(
                  builder: (_) {
                    builds++;
                    return const SizedBox.expand();
                  },
                ),
                MobileCursorOverlay(
                  cursor: cursor,
                  source: const Size(3200, 1440),
                ),
              ],
            ),
          ),
        ),
      );
      for (var i = 1; i <= 100; i++) {
        cursor.receive(packet(i, x: i * 500), 2);
      }
      await tester.pump();
      expect(cursor.visible, isTrue);
      expect(builds, 1);
      await tester.tapAt(const Offset(11, 12));
      expect(hits, 1);
      cursor.receive(packet(101, shape: 7), 2);
      await tester.pump();
      expect(builds, 1);
      await tester.pump(const Duration(milliseconds: 1201));
      expect(cursor.visible, isFalse);
      await tester.pumpWidget(const SizedBox.shrink());
      cursor.dispose();
    },
  );
}

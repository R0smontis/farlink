// SPDX-License-Identifier: GPL-3.0-only
import 'dart:math' as math;
import 'package:flutter/widgets.dart';

import '../../core/mobile_cursor.dart';

/// This layer lives inside the picture transform. Only a cached sprite moves:
/// no Flutter session snapshots or video texture rebuilds on mouse motion.
class MobileCursorOverlay extends StatelessWidget {
  const MobileCursorOverlay({
    super.key,
    required this.cursor,
    required this.source,
  });
  final MobileCursor cursor;
  final Size source;

  @override
  Widget build(BuildContext context) => IgnorePointer(
    child: RepaintBoundary(
      child: ValueListenableBuilder<int>(
        valueListenable: cursor.artwork,
        builder: (context, _, _) {
          final pixels = cursor.image;
          final shape = cursor.shape;
          final fallback = shape == 7 || shape == 6 || shape >= 15;
          final hotspot = pixels != null
              ? cursor.hotspot
              : fallback
              ? const Offset(16, 16)
              : const Offset(2, 2);
          return Flow(
            delegate: _CursorPlacement(cursor, source, hotspot),
            children: [
              RepaintBoundary(
                child: pixels != null
                    ? RawImage(
                        image: pixels,
                        width: pixels.width.toDouble(),
                        height: pixels.height.toDouble(),
                        filterQuality: FilterQuality.low,
                      )
                    : CustomPaint(
                        size: const Size.square(32),
                        painter: _SemanticCursor(shape),
                      ),
              ),
            ],
          );
        },
      ),
    ),
  );
}

class _CursorPlacement extends FlowDelegate {
  _CursorPlacement(this.cursor, this.source, this.hotspot)
    : super(repaint: cursor);
  final MobileCursor cursor;
  final Size source;
  final Offset hotspot;

  @override
  BoxConstraints getConstraintsForChild(int i, BoxConstraints constraints) =>
      const BoxConstraints(maxWidth: 128, maxHeight: 128);

  @override
  void paintChildren(FlowPaintingContext context) {
    if (!cursor.visible || source.isEmpty || context.childCount != 1) return;
    final scaleX = context.size.width / source.width;
    final scaleY = context.size.height / source.height;
    final x = cursor.point.dx * math.max(0, source.width - 1);
    final y = cursor.point.dy * math.max(0, source.height - 1);
    context.paintChild(
      0,
      transform: Matrix4.identity()
        ..translateByDouble(
          (x - hotspot.dx) * scaleX,
          (y - hotspot.dy) * scaleY,
          0,
          1,
        )
        ..scaleByDouble(scaleX, scaleY, 1, 1),
    );
  }

  @override
  bool shouldRepaint(_CursorPlacement oldDelegate) =>
      cursor != oldDelegate.cursor ||
      source != oldDelegate.source ||
      hotspot != oldDelegate.hotspot;
}

// Used while the reliable host bitmap is in flight or unavailable.
class _SemanticCursor extends CustomPainter {
  const _SemanticCursor(this.shape);
  final int shape;

  @override
  void paint(Canvas canvas, Size size) {
    final p = Path();
    final line = shape == 7 || shape == 6 || shape >= 15;
    if (shape == 7) {
      p
        ..moveTo(10, 3)
        ..lineTo(22, 3)
        ..moveTo(16, 3)
        ..lineTo(16, 29)
        ..moveTo(10, 29)
        ..lineTo(22, 29);
    } else if (line) {
      if (shape >= 15 && ![15, 18, 20, 25].contains(shape)) {
        canvas.translate(16, 16);
        canvas.rotate(
          ([21, 24, 27].contains(shape)
                  ? -1
                  : [22, 23, 28].contains(shape)
                  ? 1
                  : 2) *
              math.pi /
              4,
        );
        canvas.translate(-16, -16);
      }
      p
        ..moveTo(3, 16)
        ..lineTo(29, 16);
      if (shape == 6) {
        p
          ..moveTo(16, 3)
          ..lineTo(16, 29);
      } else {
        p
          ..moveTo(8, 11)
          ..lineTo(3, 16)
          ..lineTo(8, 21)
          ..moveTo(24, 11)
          ..lineTo(29, 16)
          ..lineTo(24, 21);
      }
    } else if (shape == 3 || shape == 13 || shape == 14) {
      canvas.translate(-8, 0);
      p
        ..moveTo(10, 18)
        ..lineTo(10, 5)
        ..quadraticBezierTo(12, 0, 14, 5)
        ..lineTo(14, 12)
        ..lineTo(24, 14)
        ..lineTo(24, 22)
        ..lineTo(21, 29)
        ..lineTo(11, 29)
        ..lineTo(4, 18)
        ..quadraticBezierTo(5, 14, 10, 18)
        ..close();
    } else {
      p
        ..moveTo(2, 2)
        ..lineTo(2, 25)
        ..lineTo(8, 19)
        ..lineTo(13, 30)
        ..lineTo(18, 28)
        ..lineTo(13, 17)
        ..lineTo(23, 17)
        ..close();
    }
    canvas.drawPath(
      p,
      Paint()
        ..color = const Color(0xffffffff)
        ..style = PaintingStyle.stroke
        ..strokeWidth = line ? 4 : 2.5
        ..strokeJoin = StrokeJoin.round,
    );
    canvas.drawPath(
      p,
      Paint()
        ..color = const Color(0xff151515)
        ..style = line ? PaintingStyle.stroke : PaintingStyle.fill
        ..strokeWidth = 2,
    );
  }

  @override
  bool shouldRepaint(_SemanticCursor oldDelegate) => oldDelegate.shape != shape;
}

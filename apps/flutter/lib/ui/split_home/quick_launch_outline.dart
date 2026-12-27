import 'package:flutter/widgets.dart';

class QuickLaunchOutline extends CustomPainter {
  const QuickLaunchOutline(this.color, {this.dash = 3, this.radius = 5});
  final double dash;
  final double radius;
  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final outline = Path()
      ..addRRect(
        RRect.fromRectAndRadius(
          (Offset.zero & size).deflate(.5),
          Radius.circular(radius),
        ),
      );
    final dashes = Path();
    for (final metric in outline.computeMetrics()) {
      for (var x = 0.0; x < metric.length; x += dash * 2) {
        dashes.addPath(metric.extractPath(x, x + dash), Offset.zero);
      }
    }
    canvas.drawPath(
      dashes,
      Paint()
        ..color = color
        ..style = PaintingStyle.stroke
        ..strokeWidth = 1,
    );
  }

  @override
  bool shouldRepaint(QuickLaunchOutline oldDelegate) =>
      color != oldDelegate.color ||
      radius != oldDelegate.radius ||
      dash != oldDelegate.dash;
}

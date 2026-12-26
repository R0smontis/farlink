import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';

/// Spreads the application columns across the available Mac content area.
/// At 600 pt this gives five 84 pt tiles, 129 pt from centre to centre.
class MacQuickLaunchGrid extends StatelessWidget {
  const MacQuickLaunchGrid({
    super.key,
    required this.children,
    required this.empty,
    required this.borderColor,
  });

  static bool get enabled => defaultTargetPlatform == TargetPlatform.macOS;
  static const tileWidth = 84.0;
  static const iconSize = 64.0;
  final List<Widget> children;
  final bool empty;
  final Color borderColor;

  @override
  Widget build(BuildContext context) {
    if (empty) {
      return CustomPaint(
        painter: _EmptyOutline(borderColor),
        child: SizedBox(
          width: double.infinity,
          height: 160,
          child: Center(child: children.single),
        ),
      );
    }
    return LayoutBuilder(
      builder: (context, bounds) {
        const minimumGap = 32.0;
        final columns =
            ((bounds.maxWidth + minimumGap) / (tileWidth + minimumGap)).floor();
        final spacing = columns < 2
            ? 0.0
            : (bounds.maxWidth - tileWidth * columns) / (columns - 1);
        return Wrap(spacing: spacing, runSpacing: 45, children: children);
      },
    );
  }
}

/// Keep the hit area stationary. Pivot between the icon and the caption so
/// they move apart without shrinking the Mac grid's 64 pt application art.
class MacQuickLaunchHover extends StatelessWidget {
  const MacQuickLaunchHover({
    super.key,
    required this.hovered,
    required this.child,
  });

  final bool hovered;
  final Widget child;

  @override
  Widget build(BuildContext context) {
    final reduceMotion = MediaQuery.disableAnimationsOf(context);
    return AnimatedScale(
      scale: hovered && !reduceMotion ? 1.08 : 1,
      alignment: const Alignment(0, .25),
      duration: reduceMotion
          ? Duration.zero
          : const Duration(milliseconds: 160),
      curve: Curves.easeOutCubic,
      child: child,
    );
  }
}

class _EmptyOutline extends CustomPainter {
  const _EmptyOutline(this.color);
  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final outline = Path()
      ..addRRect(
        RRect.fromRectAndRadius(
          (Offset.zero & size).deflate(.5),
          const Radius.circular(5),
        ),
      );
    final dashes = Path();
    for (final metric in outline.computeMetrics()) {
      for (var x = 0.0; x < metric.length; x += 6) {
        dashes.addPath(metric.extractPath(x, x + 3), Offset.zero);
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
  bool shouldRepaint(_EmptyOutline oldDelegate) => color != oldDelegate.color;
}

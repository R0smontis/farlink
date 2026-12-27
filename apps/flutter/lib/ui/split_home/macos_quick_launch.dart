import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';

import 'quick_launch_outline.dart';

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
  final List<Widget> children;
  final bool empty;
  final Color borderColor;

  @override
  Widget build(BuildContext context) {
    if (empty) {
      return CustomPaint(
        painter: QuickLaunchOutline(borderColor),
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

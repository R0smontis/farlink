import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class FloatingBallOverlay extends StatefulWidget {
  const FloatingBallOverlay({super.key, required this.onOpen});

  final void Function(BuildContext) onOpen;

  @override
  State<FloatingBallOverlay> createState() => _FloatingBallOverlayState();
}

class _FloatingBallOverlayState extends State<FloatingBallOverlay> {
  bool _dockedRight = true;
  double _y = 120;
  double? _dragX;

  @override
  Widget build(BuildContext context) {
    final size = MediaQuery.sizeOf(context);
    final mobile = switch (defaultTargetPlatform) {
      TargetPlatform.android || TargetPlatform.iOS => true,
      _ => false,
    };
    final diameter = mobile ? 48.0 : 38.0;
    final rightEdge = (size.width - diameter - 10).clamp(10.0, double.infinity);
    final left = (_dragX ?? (_dockedRight ? rightEdge : 10.0)).clamp(
      10.0,
      rightEdge,
    );
    return Positioned(
      top: _y.clamp(
        12.0,
        (size.height - diameter - 12).clamp(12.0, double.infinity),
      ),
      left: left,
      child: Builder(
        builder: (buttonContext) => GestureDetector(
          onPanUpdate: (event) => setState(() {
            _dragX = left + event.delta.dx;
            _y = (_y + event.delta.dy).clamp(
              12.0,
              (size.height - diameter - 12).clamp(12.0, double.infinity),
            );
          }),
          onPanEnd: (_) => setState(() {
            _dockedRight = left + diameter / 2 >= size.width / 2;
            _dragX = null;
          }),
          onPanCancel: () => setState(() => _dragX = null),
          child: ShadTooltip(
            builder: (_) => const Text('控制中心'),
            child: ShadButton.outline(
              width: diameter,
              height: diameter,
              padding: EdgeInsets.zero,
              decoration: ShadDecoration(
                border: ShadBorder.all(
                  radius: BorderRadius.circular(diameter / 2),
                ),
              ),
              onPressed: () => widget.onOpen(buttonContext),
              child: const Icon(LucideIcons.slidersHorizontal, size: 16),
            ),
          ),
        ),
      ),
    );
  }
}

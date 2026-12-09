import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

/// Sharp angular Farlink brand emblem (blade F + floating link bar + diamond node).
class FarlinkLogoMark extends StatelessWidget {
  const FarlinkLogoMark({
    super.key,
    required this.size,
    required this.color,
  });

  final double size;
  final Color color;

  @override
  Widget build(BuildContext context) {
    return CustomPaint(
      size: Size.square(size),
      painter: _FarlinkLogoPainter(color),
    );
  }
}

class _FarlinkLogoPainter extends CustomPainter {
  const _FarlinkLogoPainter(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final s = size.width / 24.0;
    final fill = Paint()
      ..color = color
      ..style = PaintingStyle.fill;

    // Upper blade & chamfered spine
    final topBlade = Path()
      ..moveTo(4.8 * s, 4.6 * s)
      ..lineTo(19.4 * s, 4.6 * s)
      ..lineTo(17.1 * s, 8.1 * s)
      ..lineTo(8.5 * s, 8.1 * s)
      ..lineTo(8.5 * s, 19.4 * s)
      ..lineTo(4.8 * s, 17.4 * s)
      ..close();
    canvas.drawPath(topBlade, fill);

    // Floating middle link bar with micro-gap
    final midLink = Path()
      ..moveTo(10.2 * s, 10.6 * s)
      ..lineTo(17.4 * s, 10.6 * s)
      ..lineTo(15.2 * s, 13.9 * s)
      ..lineTo(10.2 * s, 13.9 * s)
      ..close();
    canvas.drawPath(midLink, fill);

    // Lower-right 45-degree diamond signal node
    final diamondNode = Path()
      ..moveTo(16.8 * s, 15.15 * s)
      ..lineTo(18.95 * s, 17.3 * s)
      ..lineTo(16.8 * s, 19.45 * s)
      ..lineTo(14.65 * s, 17.3 * s)
      ..close();
    canvas.drawPath(diamondNode, fill);
  }

  @override
  bool shouldRepaint(_FarlinkLogoPainter oldDelegate) =>
      oldDelegate.color != color;
}

class FloatingBallOverlay extends StatefulWidget {
  const FloatingBallOverlay({super.key, required this.onOpen});

  final void Function(BuildContext) onOpen;

  @override
  State<FloatingBallOverlay> createState() => _FloatingBallOverlayState();
}

class _FloatingBallOverlayState extends State<FloatingBallOverlay> {
  bool _dockedRight = true;
  bool _hovered = false;
  double _y = 120;
  double? _dragX;

  @override
  Widget build(BuildContext context) {
    final size = MediaQuery.sizeOf(context);
    final tokens = FarlinkTokens.of(context);
    final mobile = switch (defaultTargetPlatform) {
      TargetPlatform.android || TargetPlatform.iOS => true,
      _ => false,
    };
    final diameter = mobile ? 48.0 : 40.0;
    final rightEdge = (size.width - diameter - 10).clamp(10.0, double.infinity);
    final left = (_dragX ?? (_dockedRight ? rightEdge : 10.0)).clamp(
      10.0,
      rightEdge,
    );
    final startColor = _hovered
        ? Color.lerp(tokens.brandBlue, tokens.onBrand, 0.14)!
        : tokens.brandBlue;
    final endColor = _hovered
        ? tokens.brandBlue
        : Color.lerp(tokens.brandBlue, const Color(0xFF000000), 0.18)!;

    return Positioned(
      top: _y.clamp(
        12.0,
        (size.height - diameter - 12).clamp(12.0, double.infinity),
      ),
      left: left,
      child: Builder(
        builder: (buttonContext) => Semantics(
          label: '控制中心悬浮球',
          button: true,
          child: MouseRegion(
            cursor: SystemMouseCursors.click,
            onEnter: (_) => setState(() => _hovered = true),
            onExit: (_) => setState(() => _hovered = false),
            child: ShadTooltip(
              builder: (_) => const Text('控制中心'),
              child: GestureDetector(
                behavior: HitTestBehavior.opaque,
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
                child: ShadButton.ghost(
                  width: diameter,
                  height: diameter,
                  padding: EdgeInsets.zero,
                  hoverBackgroundColor: const Color(0x00000000),
                  pressedBackgroundColor: const Color(0x00000000),
                  onPressed: () => widget.onOpen(buttonContext),
                  child: AnimatedContainer(
                    duration: const Duration(milliseconds: 140),
                    width: diameter,
                    height: diameter,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      gradient: LinearGradient(
                        begin: Alignment.topLeft,
                        end: Alignment.bottomRight,
                        colors: [startColor, endColor],
                      ),
                      border: Border.all(
                        color: tokens.onBrand.withValues(
                          alpha: _hovered ? 0.55 : 0.34,
                        ),
                        width: 1,
                      ),
                      boxShadow: [
                        const BoxShadow(
                          color: Color(0x55000000),
                          blurRadius: 1,
                          spreadRadius: 0.5,
                        ),
                        BoxShadow(
                          color: tokens.brandBlue.withValues(alpha: 0.34),
                          blurRadius: 14,
                          offset: const Offset(0, 4),
                        ),
                        const BoxShadow(
                          color: Color(0x38000000),
                          blurRadius: 10,
                          offset: Offset(0, 3),
                        ),
                      ],
                    ),
                    child: Center(
                      child: FarlinkLogoMark(
                        size: mobile ? 24 : 20,
                        color: tokens.onBrand,
                      ),
                    ),
                  ),
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }
}

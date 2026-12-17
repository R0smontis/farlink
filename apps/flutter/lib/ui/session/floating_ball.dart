import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

/// Unified Farlink App icon matching the macOS & Android launcher icon.
/// Renders the official multi-tone blue ribbon mark (or monochrome when
/// [monochrome] is true).
class FarlinkLogoMark extends StatelessWidget {
  const FarlinkLogoMark({
    super.key,
    required this.size,
    this.color,
    this.monochrome = false,
  });

  final double size;
  final Color? color;
  final bool monochrome;

  @override
  Widget build(BuildContext context) {
    return CustomPaint(
      size: Size.square(size),
      painter: _FarlinkAppMarkPainter(
        monochromeColor: monochrome ? (color ?? const Color(0xFFFFFFFF)) : null,
      ),
    );
  }
}

/// Framed App icon badge matching the macOS/Android rounded app icon.
class FarlinkAppIconBadge extends StatelessWidget {
  const FarlinkAppIconBadge({
    super.key,
    required this.size,
    this.borderRadius,
  });

  final double size;
  final double? borderRadius;

  @override
  Widget build(BuildContext context) {
    final radius = borderRadius ?? (size * 0.24);
    return ClipRRect(
      borderRadius: BorderRadius.circular(radius),
      child: Image.asset(
        'assets/app_icon.png',
        width: size,
        height: size,
        fit: BoxFit.cover,
        filterQuality: FilterQuality.medium,
        errorBuilder: (_, _, _) => Container(
          width: size,
          height: size,
          decoration: BoxDecoration(
            color: const Color(0xFFFFFFFF),
            borderRadius: BorderRadius.circular(radius),
          ),
          child: Center(child: FarlinkLogoMark(size: size * 0.68)),
        ),
      ),
    );
  }
}

class _FarlinkAppMarkPainter extends CustomPainter {
  const _FarlinkAppMarkPainter({this.monochromeColor});

  final Color? monochromeColor;

  @override
  void paint(Canvas canvas, Size size) {
    // Geometry faithfully matching apps/flutter/macos/.../app_icon_1024.png
    // and apps/flutter/android/.../ic_launcher.png (24x24 normalized grid).
    final s = size.width / 24.0;
    final lightBlue = monochromeColor ?? const Color(0xFF54C5F8);
    final midBlue = monochromeColor != null
        ? monochromeColor!.withValues(alpha: 0.84)
        : const Color(0xFF29B6F6);
    final darkBlue = monochromeColor != null
        ? monochromeColor!.withValues(alpha: 0.64)
        : const Color(0xFF01579B);

    final upperRibbon = Path()
      ..moveTo(14.316 * s, 2.0 * s)
      ..lineTo(4.0 * s, 12.316 * s)
      ..lineTo(7.176 * s, 15.492 * s)
      ..lineTo(20.668 * s, 2.0 * s)
      ..close();
    canvas.drawPath(upperRibbon, Paint()..color = lightBlue..isAntiAlias = true);

    final lowerUpperRibbon = Path()
      ..moveTo(14.316 * s, 11.526 * s)
      ..lineTo(8.764 * s, 17.078 * s)
      ..lineTo(11.94 * s, 20.254 * s)
      ..lineTo(20.668 * s, 11.526 * s)
      ..close();
    canvas.drawPath(
      lowerUpperRibbon,
      Paint()..color = lightBlue..isAntiAlias = true,
    );

    final foldDiamond = Path()
      ..moveTo(8.764 * s, 17.078 * s)
      ..lineTo(11.94 * s, 13.902 * s)
      ..lineTo(15.116 * s, 17.078 * s)
      ..lineTo(11.94 * s, 20.254 * s)
      ..close();
    canvas.drawPath(foldDiamond, Paint()..color = midBlue..isAntiAlias = true);

    final lowerTail = Path()
      ..moveTo(11.94 * s, 20.254 * s)
      ..lineTo(15.116 * s, 17.078 * s)
      ..lineTo(20.668 * s, 22.63 * s)
      ..lineTo(14.316 * s, 22.63 * s)
      ..close();
    canvas.drawPath(lowerTail, Paint()..color = darkBlue..isAntiAlias = true);
  }

  @override
  bool shouldRepaint(_FarlinkAppMarkPainter oldDelegate) =>
      oldDelegate.monochromeColor != monochromeColor;
}

enum _FloatingBallEdge { left, right, top, bottom }

class FloatingBallOverlay extends StatefulWidget {
  const FloatingBallOverlay({
    super.key,
    required this.onOpen,
    this.topInset = 12.0,
  });

  final void Function(BuildContext) onOpen;
  final double topInset;

  @override
  State<FloatingBallOverlay> createState() => _FloatingBallOverlayState();
}

class _FloatingBallOverlayState extends State<FloatingBallOverlay> {
  _FloatingBallEdge _edge = _FloatingBallEdge.right;
  bool _hovered = false;
  bool _dragging = false;
  double _x = 120;
  double _y = 120;
  double? _dragX;
  double? _dragY;

  @override
  Widget build(BuildContext context) {
    final size = MediaQuery.sizeOf(context);
    final tokens = FarlinkTokens.of(context);
    final mobile = switch (defaultTargetPlatform) {
      TargetPlatform.android || TargetPlatform.iOS => true,
      _ => false,
    };
    const margin = 10.0;
    final diameter = mobile ? 48.0 : 40.0;
    final minTop = widget.topInset < margin ? margin : widget.topInset;
    final rightEdge = (size.width - diameter - margin).clamp(
      margin,
      double.infinity,
    );
    final bottomEdge = (size.height - diameter - margin).clamp(
      minTop,
      double.infinity,
    );
    final dockedLeft = switch (_edge) {
      _FloatingBallEdge.left => margin,
      _FloatingBallEdge.right => rightEdge,
      _FloatingBallEdge.top || _FloatingBallEdge.bottom => _x.clamp(
        margin,
        rightEdge,
      ),
    };
    final dockedTop = switch (_edge) {
      _FloatingBallEdge.top => minTop,
      _FloatingBallEdge.bottom => bottomEdge,
      _FloatingBallEdge.left || _FloatingBallEdge.right => _y.clamp(
        minTop,
        bottomEdge,
      ),
    };
    final left = (_dragX ?? dockedLeft).clamp(margin, rightEdge);
    final top = (_dragY ?? dockedTop).clamp(minTop, bottomEdge);

    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final bgColor = _hovered
        ? (isDark ? const Color(0xFF282D38) : const Color(0xFFFFFFFF))
        : (isDark ? const Color(0xE81C2028) : const Color(0xF5FFFFFF));
    final borderColor = _hovered
        ? tokens.brandBlue.withValues(alpha: 0.72)
        : (isDark
            ? const Color(0xFF3A4150)
            : tokens.brandBlue.withValues(alpha: 0.28));

    void snapToNearestEdge() {
      final curX = (_dragX ?? left).clamp(margin, rightEdge);
      final curY = (_dragY ?? top).clamp(minTop, bottomEdge);
      final dLeft = curX - margin;
      final dRight = rightEdge - curX;
      final dTop = curY - minTop;
      final dBottom = bottomEdge - curY;
      var best = _FloatingBallEdge.right;
      var minDist = dRight;
      if (dLeft < minDist) {
        minDist = dLeft;
        best = _FloatingBallEdge.left;
      }
      if (dTop < minDist) {
        minDist = dTop;
        best = _FloatingBallEdge.top;
      }
      if (dBottom < minDist) {
        best = _FloatingBallEdge.bottom;
      }
      setState(() {
        _edge = best;
        _x = curX;
        _y = curY;
        _dragX = null;
        _dragY = null;
        _dragging = false;
      });
    }

    return AnimatedPositioned(
      duration: _dragging ? Duration.zero : const Duration(milliseconds: 180),
      curve: Curves.easeOutCubic,
      top: top,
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
                onPanStart: (_) => setState(() {
                  _dragging = true;
                  _dragX = left;
                  _dragY = top;
                }),
                onPanUpdate: (event) => setState(() {
                  _dragging = true;
                  _dragX = (left + event.delta.dx).clamp(margin, rightEdge);
                  _dragY = (top + event.delta.dy).clamp(minTop, bottomEdge);
                }),
                onPanEnd: (_) => snapToNearestEdge(),
                onPanCancel: snapToNearestEdge,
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
                      color: bgColor,
                      border: Border.all(color: borderColor, width: 1.2),
                      boxShadow: [
                        const BoxShadow(
                          color: Color(0x38000000),
                          blurRadius: 1,
                          spreadRadius: 0.5,
                        ),
                        BoxShadow(
                          color: tokens.brandBlue.withValues(
                            alpha: _hovered ? 0.34 : 0.22,
                          ),
                          blurRadius: 14,
                          offset: const Offset(0, 4),
                        ),
                        const BoxShadow(
                          color: Color(0x2E000000),
                          blurRadius: 10,
                          offset: Offset(0, 3),
                        ),
                      ],
                    ),
                    child: Center(
                      child: FarlinkLogoMark(
                        size: mobile ? 24 : 20,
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

import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';

import '../../theme/farlink_theme.dart';

/// Completed strokes belong to the viewed frame, not the remote input stream.
class ViewAnnotations extends ChangeNotifier {
  final List<List<Offset>> _strokes = [];

  void _start(Offset point) {
    if (_strokes.length == 128) _strokes.removeAt(0);
    _strokes.add([point]);
    notifyListeners();
  }

  void _append(Offset point) {
    if (_strokes.isEmpty) return;
    final stroke = _strokes.last;
    if (stroke.length == 4096 || (stroke.last - point).distanceSquared < 1e-7) {
      return;
    }
    stroke.add(point);
    notifyListeners();
  }

  void clear() {
    if (_strokes.isEmpty) return;
    _strokes.clear();
    notifyListeners();
  }
}

class ViewAnnotationSurface extends StatefulWidget {
  const ViewAnnotationSurface({
    super.key,
    required this.model,
    required this.enabled,
  });

  final ViewAnnotations model;
  final bool enabled;

  @override
  State<ViewAnnotationSurface> createState() => _ViewAnnotationSurfaceState();
}

class _ViewAnnotationSurfaceState extends State<ViewAnnotationSurface> {
  int? _pointer;

  @override
  void didUpdateWidget(covariant ViewAnnotationSurface oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (!widget.enabled || widget.model != oldWidget.model) _pointer = null;
  }

  Offset _normalize(PointerEvent event) {
    final box = context.findRenderObject()! as RenderBox;
    return Offset(
      (event.localPosition.dx / box.size.width).clamp(0, 1),
      (event.localPosition.dy / box.size.height).clamp(0, 1),
    );
  }

  void _end(PointerEvent event) {
    if (_pointer == event.pointer) _pointer = null;
  }

  @override
  Widget build(BuildContext context) {
    final color = FarlinkTokens.of(context).brandBlue;
    return IgnorePointer(
      ignoring: !widget.enabled,
      child: Listener(
        behavior: HitTestBehavior.opaque,
        onPointerDown: (event) {
          if (_pointer != null || (event.buttons & kPrimaryButton) == 0) return;
          _pointer = event.pointer;
          widget.model._start(_normalize(event));
        },
        onPointerMove: (event) {
          if (_pointer == event.pointer) {
            widget.model._append(_normalize(event));
          }
        },
        onPointerUp: _end,
        onPointerCancel: _end,
        child: RepaintBoundary(
          child: CustomPaint(painter: _StrokePainter(widget.model, color)),
        ),
      ),
    );
  }
}

class _StrokePainter extends CustomPainter {
  _StrokePainter(this.model, this.color) : super(repaint: model);

  final ViewAnnotations model;
  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    if (model._strokes.isEmpty) return;
    final paint = Paint()
      ..color = color
      ..strokeWidth = 3
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    for (final stroke in model._strokes) {
      final first = stroke.first;
      if (stroke.length == 1) {
        paint.style = PaintingStyle.fill;
        canvas.drawCircle(
          Offset(first.dx * size.width, first.dy * size.height),
          1.5,
          paint,
        );
      } else {
        paint.style = PaintingStyle.stroke;
        final path = Path()
          ..moveTo(first.dx * size.width, first.dy * size.height);
        for (var i = 1; i < stroke.length; i++) {
          final point = stroke[i];
          path.lineTo(point.dx * size.width, point.dy * size.height);
        }
        canvas.drawPath(path, paint);
      }
    }
  }

  @override
  bool shouldRepaint(_StrokePainter oldDelegate) =>
      model != oldDelegate.model || color != oldDelegate.color;
}

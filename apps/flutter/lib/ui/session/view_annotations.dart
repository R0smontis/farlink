import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';

import '../../theme/farlink_theme.dart';

class _AnnotationStroke {
  _AnnotationStroke(Offset point) : points = [point];

  final List<Offset> points;
  Path? cachedPath;
}

List<Offset> _decimateNormalizedStroke(List<Offset> points, {int maxPoints = 360}) {
  if (points.length <= maxPoints) return points;
  final out = <Offset>[points.first];
  final inner = points.length - 2;
  final budget = maxPoints - 2;
  for (var i = 1; i <= budget; i++) {
    final idx = 1 + ((i * inner) ~/ (budget + 1));
    final candidate = points[idx];
    if ((candidate - out.last).distanceSquared >= 1e-8) {
      out.add(candidate);
    }
  }
  if ((points.last - out.last).distanceSquared >= 1e-8 || out.length == 1) {
    out.add(points.last);
  }
  return List<Offset>.unmodifiable(out);
}
/// Completed strokes belong to the viewed frame, not the remote input stream.
class ViewAnnotations extends ChangeNotifier {
  final List<_AnnotationStroke> _strokes = [];
  // Bound retained native path geometry independently of the annotation limit.
  static const _maxCachedPoints = 16384;
  int _cachedPoints = 0;
  ({Size size, double dpr})? _paintGeometry;

  void _start(Offset point) {
    if (_strokes.length == 128) {
      final evicted = _strokes.removeAt(0);
      if (evicted.cachedPath != null) _cachedPoints -= evicted.points.length;
    }
    _strokes.add(_AnnotationStroke(point));
    notifyListeners();
  }

  void _append(Offset point) {
    if (_strokes.isEmpty) return;
    // Only the last stroke can receive points; we never cache its mutable path.
    final stroke = _strokes.last.points;
    if (stroke.length == 4096 || (stroke.last - point).distanceSquared < 1e-7) {
      return;
    }
    stroke.add(point);
    notifyListeners();
  }

  void clear() {
    if (_strokes.isEmpty) return;
    _strokes.clear();
    _cachedPoints = 0;
    _paintGeometry = null;
    notifyListeners();
  }

  void _releasePaintPaths() {
    if (_cachedPoints != 0) {
      for (final stroke in _strokes) {
        stroke.cachedPath = null;
      }
      _cachedPoints = 0;
    }
    _paintGeometry = null;
  }

  void _preparePaintGeometry(Size size, double dpr) {
    final geometry = (size: size, dpr: dpr);
    if (_paintGeometry != geometry) {
      _releasePaintPaths();
      _paintGeometry = geometry;
    }
  }

  Path _strokePath(_AnnotationStroke stroke, Size size, bool completed) {
    final cached = stroke.cachedPath;
    if (cached != null) return cached;

    final points = stroke.points;
    final first = points.first;
    final path = Path()..moveTo(first.dx * size.width, first.dy * size.height);
    for (var i = 1; i < points.length; i++) {
      final point = points[i];
      path.lineTo(point.dx * size.width, point.dy * size.height);
    }
    if (completed && points.length <= _maxCachedPoints - _cachedPoints) {
      stroke.cachedPath = path;
      _cachedPoints += points.length;
    }
    return path;
  }

  @override
  void dispose() {
    _strokes.clear();
    _cachedPoints = 0;
    _paintGeometry = null;
    super.dispose();
  }
}

class ViewAnnotationSurface extends StatefulWidget {
  const ViewAnnotationSurface({
    super.key,
    required this.model,
    required this.enabled,
    this.onStrokeCompleted,
  });

  final ViewAnnotations model;
  final bool enabled;
  final void Function(List<Offset> normalizedPoints, Color color, double width)?
      onStrokeCompleted;

  @override
  State<ViewAnnotationSurface> createState() => _ViewAnnotationSurfaceState();
}

class _ViewAnnotationSurfaceState extends State<ViewAnnotationSurface> {
  int? _pointer;

  @override
  void didUpdateWidget(covariant ViewAnnotationSurface oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (!widget.enabled || widget.model != oldWidget.model) _pointer = null;
    if (widget.model != oldWidget.model) oldWidget.model._releasePaintPaths();
  }

  @override
  void dispose() {
    // Keep annotations in the model, but not a detached viewport's paths.
    widget.model._releasePaintPaths();
    super.dispose();
  }

  Offset _normalize(PointerEvent event) {
    final box = context.findRenderObject()! as RenderBox;
    return Offset(
      (event.localPosition.dx / box.size.width).clamp(0, 1),
      (event.localPosition.dy / box.size.height).clamp(0, 1),
    );
  }

  void _end(PointerEvent event) {
    if (_pointer != event.pointer) return;
    _pointer = null;
    final strokes = widget.model._strokes;
    if (strokes.isNotEmpty && widget.onStrokeCompleted != null) {
      final pts = _decimateNormalizedStroke(strokes.last.points);
      if (pts.isNotEmpty) {
        final color = FarlinkTokens.of(context).brandBlue;
        widget.onStrokeCompleted!(pts, color, 3.5);
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    final color = FarlinkTokens.of(context).brandBlue;
    final dpr = MediaQuery.maybeDevicePixelRatioOf(context) ?? 1.0;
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
          child: CustomPaint(painter: _StrokePainter(widget.model, color, dpr)),
        ),
      ),
    );
  }
}

class _StrokePainter extends CustomPainter {
  _StrokePainter(this.model, this.color, this.dpr) : super(repaint: model);

  final ViewAnnotations model;
  final Color color;
  final double dpr;

  @override
  void paint(Canvas canvas, Size size) {
    final strokes = model._strokes;
    if (strokes.isEmpty) return;
    model._preparePaintGeometry(size, dpr);
    final paint = Paint()
      ..color = color
      ..strokeWidth = 3
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    for (var i = 0; i < strokes.length; i++) {
      final stroke = strokes[i];
      if (stroke.points.length == 1) {
        final first = stroke.points.first;
        paint.style = PaintingStyle.fill;
        canvas.drawCircle(
          Offset(first.dx * size.width, first.dy * size.height),
          1.5,
          paint,
        );
      } else {
        paint.style = PaintingStyle.stroke;
        canvas.drawPath(
          model._strokePath(stroke, size, i + 1 < strokes.length),
          paint,
        );
      }
    }
  }

  @override
  bool shouldRepaint(_StrokePainter oldDelegate) =>
      model != oldDelegate.model ||
      color != oldDelegate.color ||
      dpr != oldDelegate.dpr;
}

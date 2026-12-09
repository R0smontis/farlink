import 'dart:typed_data';
import 'dart:ui' as ui;

import 'package:farlink_app/theme/farlink_theme.dart';
import 'package:farlink_app/ui/session/view_annotations.dart';
import 'package:flutter/foundation.dart' show listEquals;
import 'package:flutter/gestures.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

class _Fixture {
  _Fixture(this.tester);
  final WidgetTester tester;
  final ViewAnnotations model = ViewAnnotations();
  final points = <List<Offset>>[];
  Size size = const Size(320, 180);
  double dpr = 1;
  Brightness brightness = Brightness.light;
  bool enabled = true;
  final surface = find.byType(ViewAnnotationSurface);

  Future<void> show() => tester.pumpWidget(
    ShadTheme(
      data: buildFarlinkTheme(brightness),
      child: MediaQuery(
        data: MediaQueryData(size: size, devicePixelRatio: dpr),
        child: Align(
          alignment: Alignment.topLeft,
          child: SizedBox.fromSize(
            size: size,
            child: ViewAnnotationSurface(model: model, enabled: enabled),
          ),
        ),
      ),
    ),
  );

  Offset toPixels(Offset normalized) =>
      Offset(normalized.dx * size.width, normalized.dy * size.height);

  Offset normalizedPosition(Offset pixels) => Offset(
    (pixels.dx / size.width).clamp(0, 1),
    (pixels.dy / size.height).clamp(0, 1),
  );

  Future<TestGesture> begin(Offset position) async {
    final local = toPixels(position);
    if (enabled) {
      if (points.length == 128) points.removeAt(0);
      points.add([normalizedPosition(local)]);
    }
    return tester.startGesture(
      tester.getTopLeft(surface) + local,
      kind: PointerDeviceKind.touch,
    );
  }

  Future<void> move(TestGesture gesture, Offset position) async {
    final local = toPixels(position);
    await gesture.moveTo(tester.getTopLeft(surface) + local);
    if (!enabled) return;
    final normalized = normalizedPosition(local);
    final stroke = points.last;
    if (stroke.length != 4096 &&
        (stroke.last - normalized).distanceSquared >= 1e-7) {
      stroke.add(normalized);
    }
  }

  Future<void> draw(List<Offset> input) async {
    final gesture = await begin(input.first);
    for (final point in input.skip(1)) {
      await move(gesture, point);
    }
    await gesture.up();
  }

  CustomPainter get painter => tester
      .widget<CustomPaint>(
        find.descendant(of: surface, matching: find.byType(CustomPaint)),
      )
      .painter!;

  void originalPaint(Canvas canvas, Size bounds) {
    final color = brightness == Brightness.light
        ? FarlinkTokens.light.brandBlue
        : FarlinkTokens.dark.brandBlue;
    final paint = Paint()
      ..color = color
      ..strokeWidth = 3
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    for (final stroke in points) {
      final first = stroke.first;
      if (stroke.length == 1) {
        paint.style = PaintingStyle.fill;
        canvas.drawCircle(
          Offset(first.dx * bounds.width, first.dy * bounds.height),
          1.5,
          paint,
        );
        continue;
      }
      paint.style = PaintingStyle.stroke;
      final path = Path()
        ..moveTo(first.dx * bounds.width, first.dy * bounds.height);
      for (final next in stroke.skip(1)) {
        path.lineTo(next.dx * bounds.width, next.dy * bounds.height);
      }
      canvas.drawPath(path, paint);
    }
  }

  Future<Uint8List> _pixels(
    void Function(Canvas canvas, Size bounds) paint,
  ) async {
    final r = ui.PictureRecorder();
    final c = Canvas(r)..scale(dpr);
    c.saveLayer(Offset.zero & size, Paint()..color = const Color(0xC6FFFFFF));
    paint(c, size);
    c.restore();
    final picture = r.endRecording();
    try {
      final result = await tester.runAsync(() async {
        final image = picture.toImageSync(
          (size.width * dpr).round(),
          (size.height * dpr).round(),
        );
        try {
          final bytes = (await image.toByteData(
            format: ui.ImageByteFormat.rawRgba,
          ))!;
          return Uint8List.fromList(
            bytes.buffer.asUint8List(bytes.offsetInBytes, bytes.lengthInBytes),
          );
        } finally {
          image.dispose();
        }
      });
      return result!;
    } finally {
      picture.dispose();
    }
  }

  Future<void> matchesReference(String label) async {
    final actual = await _pixels(painter.paint);
    final before = await _pixels(originalPaint);
    expect(listEquals(actual, before), isTrue, reason: label);
    expect(actual.any((b) => b != 0), points.isNotEmpty, reason: label);
  }

  void clear() {
    points.clear();
    model.clear();
  }

  Future<void> finish() async {
    await tester.pumpWidget(const SizedBox.shrink());
    model.dispose();
  }
}

Offset _pathPoint(int stroke, int point) => Offset(
  .10 + (point % 32) * .023,
  .10 + ((stroke + point ~/ 32 * 3) % 28) * .027,
);

void main() {
  testWidgets('Annotation paint preserves exact pixels and lifecycle', (
    tester,
  ) async {
    final f = _Fixture(tester);
    await f.show();
    await f.draw([const Offset(.16, .14)]);
    await f.draw([
      const Offset(.2, .2),
      const Offset(.5, .7),
      const Offset(.8, .2),
    ]);
    await f.draw([
      const Offset(.2, .7),
      const Offset(.5, .2),
      const Offset(.8, .7),
    ]);
    await f.draw([const Offset(.5, .42)]);
    await f.matchesReference('dot + crossing round strokes');
    await f.matchesReference('stable second paint with cached strokes');

    f.size = const Size(185, 252);
    await f.show();
    await f.matchesReference('new portrait size');
    f.dpr = 2;
    await f.show();
    await f.matchesReference('same logical size, changed DPR');
    f.brightness = Brightness.dark;
    await f.show();
    await f.matchesReference('new color with existing geometry');

    await tester.pumpWidget(const SizedBox.shrink());
    await f.show();
    await f.matchesReference('watch re-entry retains normalized strokes');
    f.enabled = false;
    await f.show();
    await f.draw([const Offset(.91, .91)]);
    await f.matchesReference('disabled annotation does not accept new input');

    f.clear();
    await f.matchesReference('clear removes all prior pixels');
    f.enabled = true;
    f.size = const Size(192, 160);
    f.dpr = 1;
    await f.show();
    await f.draw([
      for (var i = 0; i < 4100; i++)
        i >= 4096 ? const Offset(.94, .92) : _pathPoint(0, i),
    ]);
    expect(f.points.single.length, 4096);
    await f.draw([const Offset(.13, .12)]);
    await f.matchesReference('cap of 4096 points; queued tail ignored');
    for (var i = 2; i <= 128; i++) {
      await f.draw([Offset(.2 + (i % 8) * .06, .2 + (i ~/ 8) * .036)]);
    }
    expect(f.points.length, 128);
    await f.matchesReference('evicted old polyline is not drawn');

    f.clear();
    // Seventeen immutable 1024-point paths exceed the 16,384-point
    // cache budget. The uncached remainder must still draw in order.
    for (var s = 0; s < 17; s++) {
      await f.draw([for (var i = 0; i < 1024; i++) _pathPoint(s, i)]);
    }
    await f.draw([const Offset(.11, .89)]);
    expect(f.points.take(17).every((points) => points.length == 1024), isTrue);
    await f.matchesReference('uncached paths beyond the geometry budget');
    await f.matchesReference('over-budget repaint preserves ordering');
    await f.finish();
    expect(tester.takeException(), isNull);
  });
}

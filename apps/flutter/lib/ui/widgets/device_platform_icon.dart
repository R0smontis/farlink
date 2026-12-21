import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

/// Standardized, monochrome platform icons (Windows panes, macOS/iOS Apple
/// silhouette, Android bugdroid head, Linux penguin/terminal) that respect any
/// theme color passed via [color] or [IconTheme].
class DevicePlatformIcon extends StatelessWidget {
  const DevicePlatformIcon({
    super.key,
    required this.platform,
    this.osVersion = '',
    required this.size,
    this.color,
  });

  final String platform;
  final String osVersion;
  final double size;
  final Color? color;

  // Windows 11 also reports a 10.0 kernel. Match a product name only.
  static final _windows10 = RegExp(
    r'\bwin(?:dows)?\s*10\b(?!\.)',
    caseSensitive: false,
  );

  static String normalizePlatform(String raw, {String osVersion = ''}) {
    final p = raw.trim().toLowerCase();
    if (p == 'macos' ||
        p == 'darwin' ||
        p.contains('mac') ||
        p.contains('osx')) {
      return 'macos';
    }
    if (p.contains('win')) {
      final name = osVersion.trim().isEmpty ? p : osVersion;
      return _windows10.hasMatch(name) ? 'windows10' : 'windows';
    }
    if (p == 'ios' || p.contains('iphone') || p.contains('ipad')) return 'ios';
    if (p.contains('android')) return 'android';
    if (p.contains('linux') ||
        p.contains('ubuntu') ||
        p.contains('debian') ||
        p.contains('fedora') ||
        p.contains('arch')) {
      return 'linux';
    }
    return p;
  }

  @override
  Widget build(BuildContext context) {
    final effectiveColor =
        color ?? IconTheme.of(context).color ?? const Color(0xFFFFFFFF);
    final normalized = normalizePlatform(platform, osVersion: osVersion);
    return switch (normalized) {
      'windows10' => CustomPaint(
        size: Size.square(size),
        painter: _Windows10LogoPainter(effectiveColor),
      ),
      'windows' => CustomPaint(
        size: Size.square(size),
        painter: _WindowsLogoPainter(effectiveColor),
      ),
      'macos' || 'ios' => CustomPaint(
        size: Size.square(size),
        painter: _AppleLogoPainter(effectiveColor),
      ),
      'android' => CustomPaint(
        size: Size.square(size),
        painter: _AndroidLogoPainter(effectiveColor),
      ),
      'linux' => Icon(LucideIcons.terminal, size: size, color: effectiveColor),
      _ => Icon(LucideIcons.monitor, size: size, color: effectiveColor),
    };
  }
}

/// The left panes are narrower and recede toward the vertical center.
class _Windows10LogoPainter extends CustomPainter {
  const _Windows10LogoPainter(this.color);

  final Color color;

  static final _panes = Path()
    ..moveTo(1.5, 5.1)
    ..lineTo(10, 3.65)
    ..lineTo(10, 11.1)
    ..lineTo(1.5, 11.1)
    ..close()
    ..moveTo(11.8, 3.35)
    ..lineTo(22.5, 1.5)
    ..lineTo(22.5, 11.1)
    ..lineTo(11.8, 11.1)
    ..close()
    ..moveTo(1.5, 12.9)
    ..lineTo(10, 12.9)
    ..lineTo(10, 20.35)
    ..lineTo(1.5, 18.9)
    ..close()
    ..moveTo(11.8, 12.9)
    ..lineTo(22.5, 12.9)
    ..lineTo(22.5, 22.5)
    ..lineTo(11.8, 20.65)
    ..close();

  @override
  void paint(Canvas canvas, Size size) {
    canvas.save();
    canvas.scale(size.width / 24, size.height / 24);
    canvas.drawPath(_panes, Paint()..color = color);
    canvas.restore();
  }

  @override
  bool shouldRepaint(_Windows10LogoPainter oldDelegate) =>
      oldDelegate.color != color;
}

/// Standard 4-square Windows emblem (crisp uniform gap, theme-color compatible).
class _WindowsLogoPainter extends CustomPainter {
  const _WindowsLogoPainter(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final paint = Paint()
      ..color = color
      ..style = PaintingStyle.fill
      ..isAntiAlias = true;
    final pad = size.width * 0.11;
    final gap = size.width * 0.085;
    final tile = (size.width - pad * 2 - gap) / 2;
    final radius = Radius.circular(size.width * 0.04);

    final rects = [
      Rect.fromLTWH(pad, pad, tile, tile),
      Rect.fromLTWH(pad + tile + gap, pad, tile, tile),
      Rect.fromLTWH(pad, pad + tile + gap, tile, tile),
      Rect.fromLTWH(pad + tile + gap, pad + tile + gap, tile, tile),
    ];
    for (final r in rects) {
      canvas.drawRRect(RRect.fromRectAndRadius(r, radius), paint);
    }
  }

  @override
  bool shouldRepaint(_WindowsLogoPainter oldDelegate) =>
      oldDelegate.color != color;
}

/// Standard Apple logo silhouette (24x24 normalized coordinates).
class _AppleLogoPainter extends CustomPainter {
  const _AppleLogoPainter(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final s = size.width / 24.0;
    final paint = Paint()
      ..color = color
      ..style = PaintingStyle.fill
      ..isAntiAlias = true;

    // Top leaf
    final leaf = Path()
      ..moveTo(15.2 * s, 2.2 * s)
      ..cubicTo(15.45 * s, 3.65 * s, 14.8 * s, 5.1 * s, 13.85 * s, 6.0 * s)
      ..cubicTo(12.95 * s, 6.85 * s, 11.6 * s, 7.25 * s, 11.35 * s, 7.15 * s)
      ..cubicTo(11.1 * s, 5.75 * s, 11.75 * s, 4.35 * s, 12.65 * s, 3.45 * s)
      ..cubicTo(13.55 * s, 2.55 * s, 14.9 * s, 2.1 * s, 15.2 * s, 2.2 * s)
      ..close();
    canvas.drawPath(leaf, paint);

    // Apple body with iconic right-side bite
    final body = Path()
      ..moveTo(17.75 * s, 12.65 * s)
      ..cubicTo(17.75 * s, 10.7 * s, 19.35 * s, 9.7 * s, 19.42 * s, 9.65 * s)
      ..cubicTo(18.5 * s, 8.3 * s, 17.08 * s, 8.1 * s, 16.58 * s, 8.05 * s)
      ..cubicTo(15.38 * s, 7.92 * s, 14.22 * s, 8.76 * s, 13.6 * s, 8.76 * s)
      ..cubicTo(12.98 * s, 8.76 * s, 12.02 * s, 8.06 * s, 10.98 * s, 8.08 * s)
      ..cubicTo(9.64 * s, 8.1 * s, 8.4 * s, 8.86 * s, 7.72 * s, 10.05 * s)
      ..cubicTo(6.32 * s, 12.48 * s, 7.36 * s, 16.08 * s, 8.7 * s, 18.04 * s)
      ..cubicTo(9.36 * s, 19.0 * s, 10.14 * s, 20.08 * s, 11.18 * s, 20.04 * s)
      ..cubicTo(12.18 * s, 20.0 * s, 12.56 * s, 19.39 * s, 13.78 * s, 19.39 * s)
      ..cubicTo(15.0 * s, 19.39 * s, 15.34 * s, 20.04 * s, 16.38 * s, 20.02 * s)
      ..cubicTo(17.46 * s, 20.0 * s, 18.14 * s, 19.04 * s, 18.78 * s, 18.08 * s)
      ..cubicTo(19.54 * s, 16.96 * s, 19.86 * s, 15.86 * s, 19.88 * s, 15.8 * s)
      ..cubicTo(
        19.85 * s,
        15.78 * s,
        17.78 * s,
        14.98 * s,
        17.75 * s,
        12.65 * s,
      )
      ..close();
    canvas.drawPath(body, paint);
  }

  @override
  bool shouldRepaint(_AppleLogoPainter oldDelegate) =>
      oldDelegate.color != color;
}

/// Standard Android robot head silhouette (24x24 normalized coordinates).
class _AndroidLogoPainter extends CustomPainter {
  const _AndroidLogoPainter(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final s = size.width / 24.0;
    final fill = Paint()
      ..color = color
      ..style = PaintingStyle.fill
      ..isAntiAlias = true;
    final stroke = Paint()
      ..color = color
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.55 * s
      ..strokeCap = StrokeCap.round
      ..isAntiAlias = true;

    // Antennae
    canvas.drawLine(Offset(7.8 * s, 9.0 * s), Offset(5.8 * s, 5.8 * s), stroke);
    canvas.drawLine(
      Offset(16.2 * s, 9.0 * s),
      Offset(18.2 * s, 5.8 * s),
      stroke,
    );

    // Dome head with cutouts for eyes using saveLayer + BlendMode.clear
    canvas.saveLayer(Offset.zero & size, Paint());
    final head = Path()
      ..moveTo(4.4 * s, 17.0 * s)
      ..arcToPoint(
        Offset(19.6 * s, 17.0 * s),
        radius: Radius.circular(7.6 * s),
        clockwise: true,
      )
      ..lineTo(19.6 * s, 17.4 * s)
      ..quadraticBezierTo(19.6 * s, 18.4 * s, 18.6 * s, 18.4 * s)
      ..lineTo(5.4 * s, 18.4 * s)
      ..quadraticBezierTo(4.4 * s, 18.4 * s, 4.4 * s, 17.4 * s)
      ..close();
    canvas.drawPath(head, fill);

    final eyeClear = Paint()..blendMode = BlendMode.clear;
    canvas.drawCircle(Offset(9.0 * s, 14.2 * s), 1.15 * s, eyeClear);
    canvas.drawCircle(Offset(15.0 * s, 14.2 * s), 1.15 * s, eyeClear);
    canvas.restore();
  }

  @override
  bool shouldRepaint(_AndroidLogoPainter oldDelegate) =>
      oldDelegate.color != color;
}

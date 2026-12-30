import 'dart:ui' as ui;

import 'package:flutter/services.dart';

/// Only known platform names can select a bundled asset. A raw device ID or
/// an unrecognized host must never be used as a path.
String? sessionBadge(String platform) =>
    switch (platform.trim().toLowerCase()) {
      'windows' || 'win' || 'win32' => 'win',
      'macos' || 'mac' || 'darwin' => 'macos',
      'android' => 'android',
      'ios' || 'ipados' || 'iphone' => 'ios',
      'linux' => 'linux',
      'harmony' || 'harmonyos' => 'harmony',
      'androidtv' || 'tv' => 'tv',
      _ => null,
    };

Future<ui.Image> _image(String asset) async {
  final data = await rootBundle.load(asset);
  final codec = await ui.instantiateImageCodec(
    data.buffer.asUint8List(data.offsetInBytes, data.lengthInBytes),
  );
  try {
    return (await codec.getNextFrame()).image;
  } finally {
    codec.dispose();
  }
}

/// The independent window is a separate task switcher entry. Use the same
/// Farlink mark and device artwork as the desktop, at native icon resolution.
Future<Uint8List> sessionIconPng(String platform) async {
  final key = sessionBadge(platform);
  if (key == null) return Uint8List(0);
  final logo = await _image('assets/app_icon.png');
  ui.Image? badge;
  ui.Picture? picture;
  ui.Image? image;
  try {
    badge = await _image('assets/home_icons/icon_device_${key}_32_on.png');
    final recorder = ui.PictureRecorder();
    final canvas = ui.Canvas(recorder);
    final white = ui.Paint()..color = const ui.Color(0xffffffff);
    final paint = ui.Paint()..filterQuality = ui.FilterQuality.high;
    void draw(ui.Image src, ui.Rect rect) {
      canvas.drawImageRect(
        src,
        ui.Rect.fromLTWH(0, 0, src.width.toDouble(), src.height.toDouble()),
        rect,
        paint,
      );
    }

    canvas.drawRSuperellipse(
      ui.RSuperellipse.fromRectAndRadius(
        const ui.Rect.fromLTWH(20, 20, 206, 206),
        const ui.Radius.circular(49),
      ),
      white,
    );
    draw(logo, const ui.Rect.fromLTWH(21, 21, 198, 198));
    const badgeBox = ui.Rect.fromLTWH(148, 148, 101, 101);
    final edge = ui.RRect.fromRectAndRadius(
      badgeBox.inflate(5),
      const ui.Radius.circular(20),
    );
    canvas.drawShadow(
      ui.Path()..addRRect(edge),
      const ui.Color(0x55000000),
      4,
      false,
    );
    canvas.drawRRect(edge, white);
    draw(badge, badgeBox);
    picture = recorder.endRecording();
    image = await picture.toImage(256, 256);
    final bytes = await image.toByteData(format: ui.ImageByteFormat.png);
    if (bytes == null) throw StateError('Session icon encoding failed');
    return bytes.buffer.asUint8List(bytes.offsetInBytes, bytes.lengthInBytes);
  } finally {
    image?.dispose();
    picture?.dispose();
    badge?.dispose();
    logo.dispose();
  }
}

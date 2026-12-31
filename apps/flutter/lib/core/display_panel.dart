// SPDX-License-Identifier: GPL-3.0-only
import 'dart:math' as math;
import 'dart:ui' as ui;

import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';

import 'session_displays.dart';

/// The panel negotiated with the host and the viewport used for touch/cursor
/// mapping must exclude exactly the same permanent strips. Toolbar, IME,
/// status bar and gesture insets must never change a physical display mode.
class DisplayPanel {
  const DisplayPanel(this.size, this.padding);

  final SessionDisplaySize size;
  final EdgeInsets padding;

  factory DisplayPanel.of(ui.FlutterView view) => DisplayPanel.measure(
    panel: view.display.size,
    view: view.physicalSize,
    ratio: view.devicePixelRatio,
    cutouts: view.displayFeatures
        .where((f) => f.type == ui.DisplayFeatureType.cutout)
        .map((f) => f.bounds),
    iosSafe: defaultTargetPlatform == TargetPlatform.iOS
        ? EdgeInsets.fromViewPadding(view.viewPadding, view.devicePixelRatio)
        : null,
  );

  /// [cutouts] use Flutter logical view coordinates. Display and view sizes
  /// are physical. Orient the hardware panel to match the current view before
  /// subtracting margins, even if the device's natural orientation differs.
  factory DisplayPanel.measure({
    required Size panel,
    required Size view,
    required double ratio,
    required Iterable<Rect> cutouts,
    EdgeInsets? iosSafe,
  }) {
    final landscape = view.width >= view.height;
    final long = panel.longestSide;
    final short = panel.shortestSide;
    final w = landscape ? long : short;
    final h = landscape ? short : long;
    final logical = view / ratio;
    final edges = List<double>.filled(4, 0);
    for (final rect in cutouts) {
      if (!rect.isFinite ||
          rect.isEmpty ||
          !(Offset.zero & logical).overlaps(rect)) {
        continue;
      }
      final gaps = [
        rect.left,
        rect.top,
        logical.width - rect.right,
        logical.height - rect.bottom,
      ];
      final depth = [
        rect.right,
        rect.bottom,
        logical.width - rect.left,
        logical.height - rect.top,
      ];
      var side = 0;
      for (var i = 1; i < 4; i++) {
        if (gaps[i] < gaps[side] ||
            (gaps[i] == gaps[side] && depth[i] < depth[side])) {
          side = i;
        }
      }
      // Camera holes need not touch the edge. Never classify an internal
      // fold/hinge or an invalid OEM rectangle as a full cutout strip.
      if (depth[side] <= logical.shortestSide * 0.25) {
        edges[side] = math.max(edges[side], depth[side]);
      }
    }
    double portraitMirror = 0;
    if (iosSafe != null) {
      // UIKit reports horizontal safe areas, not camera rectangles. Its
      // home indicator is not a cutout. An invite may precede rotation.
      if (landscape) {
        edges[0] = math.max(edges[0], iosSafe.left);
        edges[2] = math.max(edges[2], iosSafe.right);
      } else if (iosSafe.top >= 40) {
        edges[1] = math.max(edges[1], iosSafe.top);
        portraitMirror = iosSafe.top;
      }
    }
    final pixels = edges.map((v) => (v * ratio - 1e-6).ceil()).toList();
    return DisplayPanel(
      (
        width: w.round() - pixels[0] - pixels[2],
        height:
            h.round() -
            pixels[1] -
            pixels[3] -
            (portraitMirror * ratio).round(),
      ),
      EdgeInsets.fromLTRB(
        pixels[0] / ratio,
        pixels[1] / ratio,
        pixels[2] / ratio,
        pixels[3] / ratio,
      ),
    );
  }
}

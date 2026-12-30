import 'package:flutter/widgets.dart';

import '../../core/route_preferences.dart';

const _warning = Color(0xFFFFCF4A);
const _critical = Color(0xFFFF6868);

Color? latencyWarning(double? ms) => ms == null || ms <= 40
    ? null
    : ms > 100 ? _critical : _warning;

Color? lossWarning(double? fraction) => fraction == null || fraction < .01
    ? null
    : fraction >= .05 ? _critical : _warning;

// A static desktop legitimately produces very little data. Only flag a low
// bitrate when the stream is actively delivering frames.
Color? bitrateWarning(int? bps, int fps, int preset, int cap) {
  if (bps == null || bps < 0 || fps < 20) return null;
  final limit = cap > 0 ? cap : presetBitrates[preset.clamp(0, 4)];
  if (bps < limit ~/ 50 || bps > limit * 1.5) return _critical;
  if (bps < limit ~/ 20 || bps > limit * 1.15) return _warning;
  return null;
}

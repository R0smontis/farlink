// SPDX-License-Identifier: GPL-3.0-only
import 'dart:async';
import 'dart:ui' as ui;

import 'package:flutter/foundation.dart';

/// Position and appearance use one host counter but independent high-water
/// marks. A delayed reliable bitmap can change the arrow without rewinding it.
class MobileCursor extends ChangeNotifier {
  final artwork = ValueNotifier<int>(0);
  int? _motionSeq, _shapeSeq;
  int? _slot;
  int _hash = 0;
  int _decode = 0;
  int _decodingHash = 0;
  Timer? _expiry;
  bool visible = false;
  int shape = 0;
  ui.Offset point = ui.Offset.zero;
  ui.Offset hotspot = ui.Offset.zero;
  ui.Image? image;

  static bool _newer(int next, int? previous) {
    if (previous == null) return true;
    final diff = (next - previous) & 0xffffffff;
    return diff > 0 && diff < 0x80000000;
  }

  void _show(bool next, ui.Offset pos) {
    final changed = next != visible || (next && pos != point);
    visible = next;
    point = pos;
    _expiry?.cancel();
    if (visible) {
      _expiry = Timer(const Duration(milliseconds: 1200), () {
        visible = false;
        notifyListeners();
      });
    }
    if (changed) notifyListeners();
  }

  void receive(Uint8List packet, int slot) {
    // The native bridge validates the wire format and expands bounded RGBA.
    if (slot < 0 ||
        slot >= 32 ||
        packet.length < 16 ||
        packet[0] != 70 ||
        packet[1] != 67 ||
        packet[2] != 1 ||
        packet[3] > 1 ||
        packet[9] > 1) {
      return;
    }
    final style = packet[3] == 1;
    if (packet[8] != slot && !(style && packet[8] == 255 && packet[9] == 0)) {
      return;
    }
    if (style) {
      if (packet.length < 28 || packet[14] > 28 || packet[15] > 1) return;
      final w = packet[16], h = packet[17];
      if (w > 128 ||
          h > 128 ||
          ((w == 0) != (h == 0)) ||
          (w != 0 && (packet[18] >= w || packet[19] >= h)) ||
          (packet.length != 28 && packet.length != 28 + 4 * w * h)) {
        return;
      }
    } else if (packet.length != 16) {
      return;
    }
    if (_slot != slot) {
      reset();
      _slot = slot;
    }
    final bytes = ByteData.sublistView(packet);
    final seq = bytes.getUint32(4, Endian.little);
    if (style && _newer(seq, _shapeSeq)) {
      _shapeSeq = seq;
      final next = packet[14];
      final hash = bytes.getUint64(20, Endian.little);
      if (_hash != hash || shape != next) {
        _discardImage();
        _hash = hash;
        shape = next;
        artwork.value++;
      }
      if (hash != 0 &&
          image == null &&
          _decodingHash != hash &&
          packet.length > 28) {
        _decodingHash = hash;
        final current = ++_decode;
        final origin = ui.Offset(packet[18].toDouble(), packet[19].toDouble());
        ui.decodeImageFromPixels(
          Uint8List.sublistView(packet, 28),
          packet[16],
          packet[17],
          ui.PixelFormat.rgba8888,
          (decoded) {
            if (_decode != current) {
              decoded.dispose();
              return;
            }
            _decodingHash = 0;
            image = decoded;
            hotspot = origin;
            artwork.value++;
          },
        );
      }
    }
    if ((!style || packet[15] == 1) && _newer(seq, _motionSeq)) {
      _motionSeq = seq;
      _show(
        packet[9] == 1,
        ui.Offset(
          bytes.getUint16(10, Endian.little) / 65535,
          bytes.getUint16(12, Endian.little) / 65535,
        ),
      );
    }
  }

  void _discardImage() {
    ++_decode;
    _decodingHash = 0;
    image?.dispose();
    image = null;
    hotspot = ui.Offset.zero;
  }

  void reset() {
    if (_slot == null) return;
    _slot = _motionSeq = _shapeSeq = null;
    _discardImage();
    _hash = shape = 0;
    _show(false, ui.Offset.zero);
    artwork.value++;
  }

  @override
  void dispose() {
    _expiry?.cancel();
    _discardImage();
    artwork.dispose();
    super.dispose();
  }
}

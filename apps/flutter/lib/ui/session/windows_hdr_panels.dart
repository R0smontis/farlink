import 'dart:async';
import 'dart:typed_data';

import 'package:flutter/widgets.dart';

import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';

/// The DirectComposition plane sits above Flutter. Only punch out the actual
/// cards, never the full-window pointer barriers or the gaps between menus.
class WindowsHdrPanels {
  final hud = GlobalKey();
  final main = GlobalKey();
  final submenu = GlobalKey();
  final detail = GlobalKey();
  final safety = GlobalKey();
  final privacy = GlobalKey();
  final network = GlobalKey();
  final toolbar = GlobalKey();
  final ball = GlobalKey();
  final caption = GlobalKey();
  final agent = GlobalKey();

  // Control center, safety and network are mutually exclusive. At most
  // three menu cards, HUD, watch toolbar, ball and caption are visible.
  Int32List measure(double ratio, Rect video) {
    final values = <int>[];
    void add(GlobalKey key, double radius) {
      final box = key.currentContext?.findRenderObject();
      if (box is! RenderBox ||
          !box.attached ||
          !box.hasSize ||
          box.size.isEmpty) {
        return;
      }
      final rect = Rect.fromPoints(
        box.localToGlobal(Offset.zero) * ratio,
        box.localToGlobal(box.size.bottomRight(Offset.zero)) * ratio,
      );
      if (!rect.isFinite || !rect.overlaps(video)) return;
      values.addAll([
        rect.left.floor(),
        rect.top.floor(),
        rect.right.ceil(),
        rect.bottom.ceil(),
        (radius * ratio).round(),
      ]);
    }

    final panel = farlinkPanelRadius.topLeft.x;
    final field = farlinkFieldRadius.topLeft.x;
    add(hud, field);
    add(main, panel);
    add(submenu, panel);
    add(detail, panel);
    add(safety, panel);
    add(privacy, field);
    add(network, panel);
    add(toolbar, panel);
    add(ball, 20);
    add(caption, 0);
    add(agent, panel);
    return Int32List.fromList(values);
  }
}

/// Poll only while the calibration submenu is mounted. The native side reads
/// a tiny region from a previous frame without stalling the decoder.
class WindowsHdrMeter extends StatefulWidget {
  const WindowsHdrMeter({super.key, required this.texture});
  final int texture;

  @override
  State<WindowsHdrMeter> createState() => _WindowsHdrMeterState();
}

class _WindowsHdrMeterState extends State<WindowsHdrMeter> {
  Timer? _timer;
  int _misses = 0;
  ({int? center, int? peak, int? full})? _levels;

  @override
  void initState() {
    super.initState();
    unawaited(_sample());
  }

  Future<void> _sample() async {
    final result = await FarlinkNativeBridge.hdrLevels(widget.texture);
    if (!mounted) return;
    // A busy decoder skips a non-blocking read. Keep the previous number
    // through a short miss, but never leave a stale reading on screen.
    if (result?.center != null) {
      _misses = 0;
    } else {
      _misses++;
    }
    if ((_misses == 0 || _misses >= 4 || _levels == null) &&
        _levels != result) {
      setState(() => _levels = result);
    }
    _timer = Timer(
      Duration(milliseconds: _misses > 0 && _misses < 4 ? 150 : 500),
      _sample,
    );
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    Widget row(String label, int? value) => Padding(
      padding: const EdgeInsets.symmetric(vertical: 3),
      child: Row(
        children: [
          Text(
            label,
            style: TextStyle(color: tokens.textSecondary, fontSize: 12),
          ),
          const Spacer(),
          Text(
            value == null ? '—' : '$value nit',
            style: TextStyle(color: tokens.textPrimary, fontSize: 12),
          ),
        ],
      ),
    );
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 6),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          row('中心信号峰值', _levels?.center),
          row('屏幕报告峰值', _levels?.peak),
          row('屏幕报告全屏亮度', _levels?.full),
          const SizedBox(height: 5),
          Text(
            '取画面中心 16 × 16 像素的补偿前信号，屏幕实际亮度需另行测量。',
            style: TextStyle(color: tokens.textMuted, fontSize: 11),
          ),
        ],
      ),
    );
  }
}

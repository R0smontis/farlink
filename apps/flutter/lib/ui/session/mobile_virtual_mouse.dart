import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

/// UU Remote-style coexisting floating virtual mouse for mobile remote control.
///
/// Only the floating handle / cross pad itself accepts pointer hits; the rest
/// of the viewport continues receiving normal direct touch gestures
/// simultaneously.
class MobileFloatingVirtualMouse extends StatefulWidget {
  const MobileFloatingVirtualMouse({
    super.key,
    required this.viewport,
    required this.accent,
    required this.onMoveDelta,
    required this.onLeftClick,
    required this.onLeftDown,
    required this.onLeftUp,
    required this.onRightClick,
    required this.onWheel,
  });

  final Size viewport;
  final Color accent;
  final void Function(double dxNorm, double dyNorm) onMoveDelta;
  final VoidCallback onLeftClick;
  final VoidCallback onLeftDown;
  final VoidCallback onLeftUp;
  final VoidCallback onRightClick;
  final void Function(double deltaY) onWheel;

  @override
  State<MobileFloatingVirtualMouse> createState() =>
      _MobileFloatingVirtualMouseState();
}

class _MobileFloatingVirtualMouseState
    extends State<MobileFloatingVirtualMouse> {
  static const double _collapsedSize = 44;
  static const double _padSize = 156;

  bool _expanded = false;
  bool _holdingLeft = false;
  Offset? _position;
  Timer? _wheelRepeatTimer;

  @override
  void dispose() {
    _wheelRepeatTimer?.cancel();
    if (_holdingLeft) {
      widget.onLeftUp();
    }
    super.dispose();
  }

  Offset _clampedPosition(double size) {
    final fallback = Offset(
      (widget.viewport.width - size - 88).clamp(16.0, widget.viewport.width),
      (widget.viewport.height - size - 36).clamp(16.0, widget.viewport.height),
    );
    final raw = _position ?? fallback;
    final maxX = (widget.viewport.width - size - 8).clamp(8.0, double.infinity);
    final maxY = (widget.viewport.height - size - 8).clamp(8.0, double.infinity);
    return Offset(raw.dx.clamp(8.0, maxX), raw.dy.clamp(8.0, maxY));
  }

  void _startWheelRepeat(double delta) {
    widget.onWheel(delta);
    _wheelRepeatTimer?.cancel();
    _wheelRepeatTimer = Timer.periodic(
      const Duration(milliseconds: 90),
      (_) => widget.onWheel(delta),
    );
  }

  void _stopWheelRepeat() {
    _wheelRepeatTimer?.cancel();
    _wheelRepeatTimer = null;
  }

  @override
  Widget build(BuildContext context) {
    if (widget.viewport.width < 120 || widget.viewport.height < 120) {
      return const SizedBox.shrink();
    }
    final size = _expanded ? _padSize : _collapsedSize;
    final pos = _clampedPosition(size);

    return Positioned(
      key: const ValueKey('mobile-virtual-mouse'),
      left: pos.dx,
      top: pos.dy,
      width: size,
      height: size,
      child: _expanded ? _buildExpandedPad(pos) : _buildCollapsedBall(pos),
    );
  }

  Widget _buildCollapsedBall(Offset pos) {
    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTap: () => setState(() {
        _expanded = true;
        _position = Offset(
          pos.dx - (_padSize - _collapsedSize) / 2,
          pos.dy - (_padSize - _collapsedSize) / 2,
        );
      }),
      onPanUpdate: (d) {
        setState(() {
          _position = pos + d.delta;
        });
      },
      child: Container(
        decoration: BoxDecoration(
          color: const Color(0xCC1E232D),
          shape: BoxShape.circle,
          border: Border.all(color: const Color(0x55FFFFFF), width: 1),
          boxShadow: const [
            BoxShadow(
              color: Color(0x66000000),
              blurRadius: 8,
              offset: Offset(0, 2),
            ),
          ],
        ),
        alignment: Alignment.center,
        child: const Icon(
          LucideIcons.mouse,
          size: 20,
          color: Color(0xFFFFFFFF),
        ),
      ),
    );
  }

  Widget _buildExpandedPad(Offset pos) {
    const armThick = 50.0;
    const armBg = Color(0xB35A606D);
    const armBorder = Color(0xCCFFFFFF);

    Widget armButton({
      required Alignment alignment,
      required Size buttonSize,
      required BorderRadius radius,
      required IconData icon,
      VoidCallback? onTap,
      GestureTapDownCallback? onTapDown,
      VoidCallback? onTapUp,
      VoidCallback? onTapCancel,
      VoidCallback? onLongPressStart,
      VoidCallback? onLongPressEnd,
      bool active = false,
      String? tooltip,
    }) {
      return Align(
        alignment: alignment,
        child: GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: onTap,
          onTapDown: onTapDown,
          onTapUp: onTapUp != null ? (_) => onTapUp() : null,
          onTapCancel: onTapCancel,
          onLongPressStart:
              onLongPressStart != null ? (_) => onLongPressStart() : null,
          onLongPressEnd:
              onLongPressEnd != null ? (_) => onLongPressEnd() : null,
          child: Semantics(
            label: tooltip,
            child: Container(
              width: buttonSize.width,
              height: buttonSize.height,
              decoration: BoxDecoration(
                color: active ? widget.accent.withValues(alpha: 0.85) : armBg,
                borderRadius: radius,
                border: Border.all(color: armBorder, width: 0.9),
              ),
              alignment: Alignment.center,
              child: Icon(icon, size: 16, color: const Color(0xFFFFFFFF)),
            ),
          ),
        ),
      );
    }

    return Stack(
      clipBehavior: Clip.none,
      children: [
        // Top arm: scroll up
        armButton(
          alignment: Alignment.topCenter,
          buttonSize: const Size(armThick, 52),
          radius: const BorderRadius.vertical(top: Radius.circular(10)),
          icon: LucideIcons.chevronUp,
          tooltip: '向上滚动',
          onTapDown: (_) => _startWheelRepeat(36.0),
          onTapUp: _stopWheelRepeat,
          onTapCancel: _stopWheelRepeat,
        ),
        // Bottom arm: scroll down
        armButton(
          alignment: Alignment.bottomCenter,
          buttonSize: const Size(armThick, 52),
          radius: const BorderRadius.vertical(bottom: Radius.circular(10)),
          icon: LucideIcons.chevronDown,
          tooltip: '向下滚动',
          onTapDown: (_) => _startWheelRepeat(-36.0),
          onTapUp: _stopWheelRepeat,
          onTapCancel: _stopWheelRepeat,
        ),
        // Left arm: left click / press-and-hold to drag (releases cleanly on lift)
        armButton(
          alignment: Alignment.centerLeft,
          buttonSize: const Size(52, armThick),
          radius: const BorderRadius.horizontal(left: Radius.circular(10)),
          icon: LucideIcons.chevronLeft,
          tooltip: '鼠标左键',
          active: _holdingLeft,
          onTap: () {
            if (_holdingLeft) {
              setState(() => _holdingLeft = false);
              widget.onLeftUp();
            } else {
              widget.onLeftClick();
            }
          },
          onLongPressStart: () {
            HapticFeedback.selectionClick();
            setState(() => _holdingLeft = true);
            widget.onLeftDown();
          },
          onLongPressEnd: () {
            if (_holdingLeft) {
              setState(() => _holdingLeft = false);
              widget.onLeftUp();
            }
          },
        ),

        // Right arm: right click
        armButton(
          alignment: Alignment.centerRight,
          buttonSize: const Size(52, armThick),
          radius: const BorderRadius.horizontal(right: Radius.circular(10)),
          icon: LucideIcons.chevronRight,
          tooltip: '鼠标右键',
          onTap: widget.onRightClick,
        ),
        // Center blue/white knob: drag to move remote cursor, tap to left-click,
        // double-tap to collapse back to compact mouse ball.
        Align(
          alignment: Alignment.center,
          child: GestureDetector(
            behavior: HitTestBehavior.opaque,
            onTap: widget.onLeftClick,
            onDoubleTap: () => setState(() {
              _expanded = false;
              _position = Offset(
                pos.dx + (_padSize - _collapsedSize) / 2,
                pos.dy + (_padSize - _collapsedSize) / 2,
              );
            }),
            onPanUpdate: (d) {
              final w = widget.viewport.width > 1 ? widget.viewport.width : 1;
              final h = widget.viewport.height > 1 ? widget.viewport.height : 1;
              widget.onMoveDelta(d.delta.dx / w * 1.45, d.delta.dy / h * 1.45);
            },
            child: Container(
              width: 48,
              height: 48,
              decoration: BoxDecoration(
                color: widget.accent.withValues(alpha: 0.92),
                shape: BoxShape.circle,
                border: Border.all(color: const Color(0xFFFFFFFF), width: 2),
                boxShadow: const [
                  BoxShadow(
                    color: Color(0x55000000),
                    blurRadius: 6,
                    offset: Offset(0, 2),
                  ),
                ],
              ),
              alignment: Alignment.center,
              child: const Icon(
                LucideIcons.move,
                size: 18,
                color: Color(0xFFFFFFFF),
              ),
            ),
          ),
        ),
        // Compact collapse/reposition badge at top-right corner of the cross
        Positioned(
          top: 2,
          right: 2,
          child: GestureDetector(
            behavior: HitTestBehavior.opaque,
            onTap: () => setState(() {
              _expanded = false;
              _position = Offset(
                pos.dx + (_padSize - _collapsedSize) / 2,
                pos.dy + (_padSize - _collapsedSize) / 2,
              );
            }),
            onPanUpdate: (d) => setState(() => _position = pos + d.delta),
            child: Container(
              width: 24,
              height: 24,
              decoration: BoxDecoration(
                color: const Color(0xCC1E232D),
                shape: BoxShape.circle,
                border: Border.all(color: const Color(0x66FFFFFF), width: 0.8),
              ),
              alignment: Alignment.center,
              child: const Icon(
                LucideIcons.minimize2,
                size: 12,
                color: Color(0xFFFFFFFF),
              ),
            ),
          ),
        ),
      ],
    );
  }
}

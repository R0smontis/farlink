import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

/// Legacy floating cross pad retained for iOS.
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

/// Android touch mode has a movable mouse body. In pointer mode the viewport
/// owns motion and the two independent buttons stay at the bottom.
class AndroidVirtualMouse extends StatefulWidget {
  const AndroidVirtualMouse({
    super.key,
    required this.trackpadMode,
    this.showButtons = false,
    required this.availableRect,
    required this.pictureRect,
    required this.cursorNorm,
    required this.onCursorChanged,
    required this.sendMouse,
  });

  final bool trackpadMode;
  final bool showButtons;

  /// Both rectangles use overlay-local logical pixels. Keep the full transformed
  /// picture (including offscreen portions) for the inverse mapping.
  final Rect availableRect;
  final Rect pictureRect;
  final Offset cursorNorm;
  final ValueChanged<Offset> onCursorChanged;
  final void Function(int flag, Offset norm, double wheel) sendMouse;

  @override
  State<AndroidVirtualMouse> createState() => _AndroidVirtualMouseState();
}

enum _MousePart { ball, left, right, wheel, grip, palm }

class _AndroidVirtualMouseState extends State<AndroidVirtualMouse>
    with WidgetsBindingObserver {
  static const _body = Size(134, 150);
  static const _ball = Size.square(36);
  // Include the hit target for the external close button.
  static const _frame = Size(158, 170);
  static const _pivot = Offset(67, 95);
  Offset get _tip => const Offset(-97, -88) * _scale;
  static const _ink = Color(0xff28415f);
  static const _line = Color(0x8028415f);
  static const _blue = Color(0xadbee3ff);
  static const _pressed = Color(0x805091ff);
  static const _buttons = {_MousePart.left: 1, _MousePart.right: 3};

  // One owner per hit region. Extra fingers cannot release someone else's
  // button, and a second finger can move the palm during a left-button hold.
  final _touches = <_MousePart, ({int pointer, Offset? start})>{};
  bool _expanded = false;
  Offset? _ballCenter;
  // Android's bridge accepts 12 scroll units per notch, with a minimum
  // of one notch for any non-zero event. Quantize by travel, not sample rate.
  double _wheelTravel = 0;
  static const double _notch = 12;
  // Several move events (or a move and an up) can precede the next build.
  late Offset _cursor = widget.cursorNorm;

  Rect get _area => widget.availableRect;
  Rect get _visible => widget.pictureRect.intersect(_area);
  double get _scale => math.min(
    1,
    math.min(_area.width / _frame.width, _area.height / _frame.height),
  );
  bool get _fits => _scale >= .65;
  bool get _buttonsFit => _area.width >= 144 && _area.height >= 56;
  bool get _hidden =>
      _visible.isEmpty ||
      _area.width < _ball.width ||
      _area.height < _ball.height;
  Offset get _rawPoint =>
      widget.pictureRect.topLeft +
      Offset(
        widget.pictureRect.width * _cursor.dx,
        widget.pictureRect.height * _cursor.dy,
      );

  Offset get _point => _limit(_rawPoint, _visible);

  Offset _limit(Offset point, Rect rect) => Offset(
    point.dx.clamp(rect.left, rect.right),
    point.dy.clamp(rect.top, rect.bottom),
  );

  Offset get _iconCenter => _limit(
    _ballCenter ?? _area.bottomRight - const Offset(106, 58),
    _area.deflate(_ball.width / 2),
  );

  Offset _bodyCenter(Offset desired) {
    final pivot = _pivot * _scale;
    final frame = _frame * _scale;
    final travel = Size(
      math.max(0, _area.width - frame.width),
      math.max(0, _area.height - frame.height),
    );
    return _limit(desired, (_area.topLeft + pivot) & travel);
  }

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
  }

  @override
  void didUpdateWidget(AndroidVirtualMouse oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.cursorNorm != widget.cursorNorm) _cursor = widget.cursorNorm;
    // A rail that fades away changes the picture size during a long drag.
    // Keep the owner until the actual control disappears.
    if (oldWidget.trackpadMode != widget.trackpadMode ||
        oldWidget.showButtons != widget.showButtons ||
        _hidden ||
        (widget.trackpadMode ? !_buttonsFit : _expanded && !_fits)) {
      _release();
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state != AppLifecycleState.resumed && _touches.isNotEmpty) {
      setState(_release);
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _release();
    super.dispose();
  }

  void _send(int flag, [double wheel = 0]) {
    // A pan or the IME may move the old hotspot out of view. Re-anchor only
    // on explicit input, never warp the remote mouse during a layout change.
    if ((flag == 0 || flag == 7) && _rawPoint != _point) {
      _setCursor(_point);
    }
    widget.sendMouse(flag, _cursor, wheel);
  }

  void _release() {
    for (final button in _buttons.entries) {
      if (_touches.containsKey(button.key)) _send(button.value + 1);
    }
    _touches.clear();
  }

  void _setCursor(Offset target) {
    final picture = widget.pictureRect;
    final point = target - picture.topLeft;
    _cursor = Offset(
      (point.dx / picture.width).clamp(0.0, 1.0),
      (point.dy / picture.height).clamp(0.0, 1.0),
    );
    widget.onCursorChanged(_cursor);
  }

  void _moveTo(Offset target) {
    _setCursor(_limit(target, _visible));
    widget.sendMouse(0, _cursor, 0);
  }

  void _tap(_MousePart part, {bool wheelUp = true}) {
    switch (part) {
      case _MousePart.ball:
        if (!_fits) return;
        final center = _bodyCenter(_iconCenter);
        setState(() => _expanded = true);
        _moveTo(center + _tip);
      case _MousePart.wheel:
        _send(7, wheelUp ? _notch : -_notch);
      case _MousePart.grip:
      case _MousePart.left:
      case _MousePart.right:
        final down = _buttons[part] ?? 5;
        _send(0);
        _send(down);
        _send(down + 1);
      case _MousePart.palm:
        break;
    }
  }

  void _drag(_MousePart part, PointerMoveEvent event) {
    final touch = _touches[part];
    if (touch == null || touch.pointer != event.pointer) return;
    var delta = event.delta;
    if (touch.start != null) {
      delta = event.position - touch.start!;
      if (delta.distance < 4) return;
      _touches[part] = (pointer: event.pointer, start: null);
    }
    switch (part) {
      case _MousePart.ball:
        setState(() => _ballCenter = _iconCenter + delta);
      case _MousePart.wheel:
        if (_wheelTravel * delta.dy < 0) _wheelTravel = 0;
        _wheelTravel += delta.dy;
        final steps = (_wheelTravel / _notch).truncate();
        if (steps != 0) {
          _wheelTravel -= steps * _notch;
          _send(7, -steps * _notch);
        }
      case _MousePart.palm:
      case _MousePart.grip:
      case _MousePart.left:
        if (widget.trackpadMode) return;
        setState(() => _moveTo(_point + delta));
      case _MousePart.right:
        break;
    }
  }

  Widget _region(_MousePart part, String label, {Widget? child}) {
    final down = _buttons[part];
    void end(PointerEvent event) {
      final touch = _touches[part];
      if (touch == null || touch.pointer != event.pointer) return;
      setState(() => _touches.remove(part));
      if (down != null) {
        _send(down + 1);
      } else if (event is PointerUpEvent && touch.start != null) {
        _tap(part, wheelUp: event.localPosition.dy < 30);
      }
    }

    return Semantics(
      label: label,
      excludeSemantics: true,
      button: part != _MousePart.palm,
      onTap: part == _MousePart.palm ? null : () => _tap(part),
      child: Listener(
        behavior: HitTestBehavior.opaque,
        onPointerDown: (event) {
          if (_touches.containsKey(part)) return;
          if (part == _MousePart.wheel) _wheelTravel = 0;
          setState(
            () => _touches[part] = (
              pointer: event.pointer,
              start: event.position,
            ),
          );
          if (part == _MousePart.wheel || down != null) _send(0);
          if (down != null) _send(down);
        },
        onPointerMove: (event) => _drag(part, event),
        onPointerUp: end,
        onPointerCancel: end,
        child: ColoredBox(
          color: _touches.containsKey(part) && down != null
              ? _pressed
              : const Color(0x00000000),
          child: child,
        ),
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    if (_hidden) {
      return const SizedBox.shrink();
    }
    return Stack(
      fit: StackFit.expand,
      children: [
        if (!widget.trackpadMode || widget.showButtons) _controls(),
        if (widget.trackpadMode || (_expanded && _fits))
          _MouseArrow(point: _point, bounds: _visible),
      ],
    );
  }

  Widget _controls() {
    if (widget.trackpadMode) return _trackpadButtons();
    if (!_expanded || !_fits) return _collapsedMouse();
    return _expandedMouse();
  }

  Widget _trackpadButtons() {
    if (!_buttonsFit) return const SizedBox.shrink();
    return Positioned(
      key: const ValueKey('mobile-mouse-buttons'),
      left: _area.center.dx - 72,
      top: _area.bottom - 56,
      width: 144,
      height: 46,
      child: Row(
        children: [
          for (final part in _buttons.keys) ...[
            if (part == _MousePart.right) const SizedBox(width: 8),
            Expanded(
              child: ClipRRect(
                borderRadius: BorderRadius.circular(12),
                child: ColoredBox(
                  color: const Color(0x96222934),
                  child: _region(
                    part,
                    part == _MousePart.left ? '鼠标左键' : '鼠标右键',
                    child: Center(
                      child: Text(
                        part == _MousePart.left ? '左键' : '右键',
                        style: const TextStyle(
                          fontSize: 14,
                          color: Color(0xffffffff),
                        ),
                      ),
                    ),
                  ),
                ),
              ),
            ),
          ],
        ],
      ),
    );
  }

  Widget _collapsedMouse() {
    return Positioned.fromRect(
      key: const ValueKey('mobile-virtual-mouse'),
      rect: Rect.fromCenter(
        center: _iconCenter,
        width: _ball.width,
        height: _ball.height,
      ),
      child: _region(
        _MousePart.ball,
        '展开虚拟鼠标',
        child: const DecoratedBox(
          decoration: BoxDecoration(
            color: Color(0xd41b202a),
            shape: BoxShape.circle,
            boxShadow: [BoxShadow(color: Color(0x44000000), blurRadius: 4)],
          ),
          child: Icon(LucideIcons.mouse, size: 19, color: Color(0xffffffff)),
        ),
      ),
    );
  }

  Widget _expandedMouse() {
    final center = _bodyCenter(_point - _tip);
    return Positioned(
      left: center.dx - _pivot.dx * _scale,
      top: center.dy - _pivot.dy * _scale,
      width: _frame.width * _scale,
      height: _frame.height * _scale,
      child: FittedBox(
        child: SizedBox.fromSize(
          size: _frame,
          child: Stack(
            children: [
              Positioned(
                key: const ValueKey('mobile-virtual-mouse'),
                left: 0,
                bottom: 0,
                width: _body.width,
                height: _body.height,
                child: _mouseBody(),
              ),
              Positioned(
                top: 0,
                right: 0,
                width: 36,
                height: 36,
                child: Semantics(
                  label: '收起虚拟鼠标',
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onTap: () => setState(() {
                      _release();
                      _expanded = false;
                      _ballCenter = center;
                    }),
                    child: const Center(
                      child: DecoratedBox(
                        decoration: BoxDecoration(
                          color: Color(0xf0000000),
                          shape: BoxShape.circle,
                        ),
                        child: Padding(
                          padding: EdgeInsets.all(4),
                          child: Icon(
                            LucideIcons.x,
                            size: 14,
                            color: Color(0xffffffff),
                          ),
                        ),
                      ),
                    ),
                  ),
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }

  Widget _mouseBody() {
    const radius = BorderRadius.vertical(
      top: Radius.circular(34),
      bottom: Radius.circular(48),
    );
    return DecoratedBox(
      decoration: BoxDecoration(
        color: _blue,
        borderRadius: radius,
        border: Border.all(color: const Color(0xb3e8f6ff)),
      ),
      child: ClipRRect(
        borderRadius: radius,
        child: Stack(
          fit: StackFit.expand,
          children: [
            Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                SizedBox(
                  height: 68,
                  child: Row(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      Expanded(child: _region(_MousePart.left, '鼠标左键')),
                      const SizedBox(width: 1, child: ColoredBox(color: _line)),
                      Expanded(child: _region(_MousePart.right, '鼠标右键')),
                    ],
                  ),
                ),
                const SizedBox(
                  height: 1,
                  width: double.infinity,
                  child: ColoredBox(color: _line),
                ),
                Expanded(child: _region(_MousePart.palm, '移动鼠标')),
              ],
            ),
            Positioned(
              top: 0,
              left: 49,
              width: 36,
              height: 60,
              child: _region(
                _MousePart.wheel,
                '鼠标滚轮',
                child: Center(
                  child: Container(
                    width: 16,
                    height: 34,
                    decoration: BoxDecoration(
                      borderRadius: BorderRadius.circular(8),
                      color: _ink,
                    ),
                    alignment: Alignment.center,
                    child: const Icon(
                      LucideIcons.gripVertical,
                      size: 14,
                      color: Color(0xffd8ecff),
                    ),
                  ),
                ),
              ),
            ),
            Positioned(
              top: 50,
              left: 42,
              width: 50,
              height: 37,
              child: _region(
                _MousePart.grip,
                '鼠标中键',
                child: Center(
                  child: Container(
                    width: 36,
                    height: 22,
                    decoration: BoxDecoration(
                      color: const Color(0xffc1e1fa),
                      borderRadius: BorderRadius.circular(11),
                      border: Border.all(color: _line),
                    ),
                    child: const Icon(LucideIcons.equal, size: 17, color: _ink),
                  ),
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }
}

/// Draw above the pad at a constant size, even at high zoom. Reflect the
/// arrow near an edge so the hotspot can reach the last pixel of the picture.
class _MouseArrow extends StatelessWidget {
  const _MouseArrow({required this.point, required this.bounds});

  final Offset point;
  final Rect bounds;

  @override
  Widget build(BuildContext context) {
    final left = point.dx + 18 > bounds.right;
    final up = point.dy + 24 > bounds.bottom;
    return Positioned(
      key: const ValueKey('android-mouse-arrow'),
      left: point.dx,
      top: point.dy,
      child: IgnorePointer(
        child: Transform.scale(
          alignment: Alignment.topLeft,
          scaleX: left ? -1 : 1,
          scaleY: up ? -1 : 1,
          child: const CustomPaint(
            size: Size(18, 24),
            painter: _ArrowPainter(),
          ),
        ),
      ),
    );
  }
}

class _ArrowPainter extends CustomPainter {
  const _ArrowPainter();

  @override
  void paint(Canvas canvas, Size size) {
    final arrow = Path()
      ..moveTo(0, 0)
      ..lineTo(16, 13)
      ..lineTo(10, 13)
      ..lineTo(14, 21)
      ..lineTo(10, 23)
      ..lineTo(6, 15)
      ..lineTo(1, 19)
      ..close();
    canvas.drawPath(arrow, Paint()..color = const Color(0xffffffff));
    canvas.drawPath(
      arrow,
      Paint()
        ..style = PaintingStyle.stroke
        ..strokeJoin = StrokeJoin.round
        ..strokeWidth = 1.5
        ..color = const Color(0xff111621),
    );
  }

  @override
  bool shouldRepaint(_ArrowPainter oldDelegate) => false;
}

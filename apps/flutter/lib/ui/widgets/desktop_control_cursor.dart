import 'package:flutter/gestures.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart' show MouseTrackerAnnotation;
import 'package:flutter/widgets.dart';

/// The streamed desktop owns its cursor, including a remote pointing hand.
class RemoteDesktopMouseRegion extends MouseRegion {
  const RemoteDesktopMouseRegion({
    super.key,
    required super.cursor,
    super.onEnter,
    super.onExit,
    required super.child,
  });

  @override
  RenderMouseRegion createRenderObject(BuildContext context) {
    final region = _RemoteRegion();
    updateRenderObject(context, region);
    return region;
  }
}

class _RemoteRegion extends RenderMouseRegion {}

/// Apply the desktop arrow to local controls, including popovers and third-party
/// controls that hard-code a pointing hand. Keep all original hover handlers.
class DesktopControlCursor extends SingleChildRenderObjectWidget {
  const DesktopControlCursor({super.key, required super.child});

  @override
  RenderObject createRenderObject(BuildContext context) => _ControlCursorBox();
}

class _ControlCursorBox extends RenderProxyBox {
  @override
  bool hitTestChildren(BoxHitTestResult result, {required Offset position}) {
    // Flutter picks the first non-deferred cursor in hit-test order. Reserve
    // that position and resolve it from the same hit, without a second walk
    // through the render tree or mutating the control under the pointer.
    final policy = _CursorPolicy();
    result.add(HitTestEntry(policy));
    final hit = super.hitTestChildren(result, position: position);
    for (final entry in result.path) {
      final Object target = entry.target;
      if (target is _RemoteRegion) break;
      if (target is MouseTrackerAnnotation &&
          target.cursor != MouseCursor.defer) {
        policy.useArrow =
            target.cursor == SystemMouseCursors.click ||
            target.cursor == SystemMouseCursors.grab;
        break;
      }
    }
    return hit;
  }
}

class _CursorPolicy extends MouseTrackerAnnotation implements HitTestTarget {
  bool useArrow = false;

  @override
  MouseCursor get cursor =>
      useArrow ? SystemMouseCursors.basic : MouseCursor.defer;

  @override
  void handleEvent(PointerEvent event, HitTestEntry entry) {}
}

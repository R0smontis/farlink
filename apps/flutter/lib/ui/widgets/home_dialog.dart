import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

/// Keep the sheet in the current Flutter view. The same route animation drives
/// both directions, including a dismissal partway through presentation.
Future<T?> showHomeDialog<T>({
  required BuildContext context,
  required WidgetBuilder builder,
  Color? barrierColor,
  bool barrierDismissible = true,
}) {
  if (defaultTargetPlatform != TargetPlatform.macOS) {
    return showShadDialog<T>(
      context: context,
      builder: builder,
      barrierColor: barrierColor ?? const Color(0xcc000000),
      barrierDismissible: barrierDismissible,
    );
  }
  final reduceMotion = MediaQuery.disableAnimationsOf(context);
  final dark = ShadTheme.of(context).brightness == Brightness.dark;
  final distance = (MediaQuery.sizeOf(context).height * .024).clamp(10.0, 20.0);
  return Navigator.of(context, rootNavigator: true).push(
    ShadDialogRoute<T>(
      pageBuilder: builder,
      barrierDismissible: barrierDismissible,
      barrierLabel: '关闭',
      barrierColor: barrierColor ?? Color(dark ? 0x66000000 : 0x33000000),
      transitionDuration: reduceMotion
          ? Duration.zero
          : const Duration(milliseconds: 230),
      reverseTransitionDuration: reduceMotion
          ? Duration.zero
          : const Duration(milliseconds: 190),
      transitionBuilder: (_, animation, _, child) => FadeTransition(
        opacity: animation,
        child: AnimatedBuilder(
          animation: animation,
          builder: (_, sheet) => Transform.translate(
            key: const ValueKey('home-sheet-offset'),
            offset: Offset(0, -distance * (1 - animation.value)),
            child: sheet,
          ),
          child: child,
        ),
      ),
    ),
  );
}

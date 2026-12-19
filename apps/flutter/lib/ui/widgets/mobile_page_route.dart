import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

const Duration kMobileSecondaryForwardDuration = Duration(milliseconds: 280);
const Duration kMobileSecondaryReverseDuration = Duration(milliseconds: 240);
const Curve kMobileSecondaryForwardCurve = Curves.easeOutCubic;
const Curve kMobileSecondaryReverseCurve = Curves.easeInCubic;

/// Shared FlClash-inspired secondary page show/hide transition used identically
/// by pushed [MobileSecondaryPageRoute] screens and nested mobile shell subviews.
Widget buildMobileSecondaryTransition({
  required Animation<double> animation,
  required Animation<double> secondaryAnimation,
  required Widget child,
}) {
  final primaryCurve = CurvedAnimation(
    parent: animation,
    curve: kMobileSecondaryForwardCurve,
    reverseCurve: kMobileSecondaryReverseCurve,
  );
  final secondaryCurve = CurvedAnimation(
    parent: secondaryAnimation,
    curve: kMobileSecondaryForwardCurve,
    reverseCurve: kMobileSecondaryReverseCurve,
  );
  final incomingSlide = Tween<Offset>(
    begin: const Offset(1.0, 0.0),
    end: Offset.zero,
  ).animate(primaryCurve);
  final incomingFade = Tween<double>(
    begin: 0.94,
    end: 1.0,
  ).animate(primaryCurve);
  final outgoingParallax = Tween<Offset>(
    begin: Offset.zero,
    end: const Offset(-0.22, 0.0),
  ).animate(secondaryCurve);
  final outgoingScale = Tween<double>(
    begin: 1.0,
    end: 0.97,
  ).animate(secondaryCurve);

  return SlideTransition(
    position: outgoingParallax,
    child: ScaleTransition(
      scale: outgoingScale,
      child: SlideTransition(
        position: incomingSlide,
        child: FadeTransition(
          opacity: incomingFade,
          child: Builder(
            builder: (context) {
              final tokens = FarlinkTokens.of(context);
              return ColoredBox(
                color: tokens.workspaceBg,
                child: child,
              );

            },
          ),
        ),
      ),
    ),
  );

}

/// FlClash-inspired smooth slide + parallax + fade secondary page route
/// for Android/mobile flows instead of cramped center modal dialogs.
class MobileSecondaryPageRoute<T> extends PageRoute<T> {
  MobileSecondaryPageRoute({
    required this.builder,
    super.settings,
  });

  final WidgetBuilder builder;

  @override
  bool get opaque => true;

  @override
  bool get barrierDismissible => false;

  @override
  Color? get barrierColor => null;

  @override
  String? get barrierLabel => null;

  @override
  bool get maintainState => true;

  @override
  Duration get transitionDuration => kMobileSecondaryForwardDuration;

  @override
  Duration get reverseTransitionDuration => kMobileSecondaryReverseDuration;

  @override
  Widget buildPage(
    BuildContext context,
    Animation<double> animation,
    Animation<double> secondaryAnimation,
  ) {
    return builder(context);
  }

  @override
  Widget buildTransitions(
    BuildContext context,
    Animation<double> animation,
    Animation<double> secondaryAnimation,
    Widget child,
  ) {
    return buildMobileSecondaryTransition(
      animation: animation,
      secondaryAnimation: secondaryAnimation,
      child: child,
    );
  }
}

Future<T?> pushMobileSecondaryPage<T>(
  BuildContext context, {
  required String title,
  required WidgetBuilder bodyBuilder,
  List<Widget> Function(BuildContext pageContext)? actionsBuilder,
  Widget Function(BuildContext pageContext)? footerBuilder,
}) {
  return Navigator.of(context).push<T>(
    MobileSecondaryPageRoute<T>(
      builder: (pageCtx) => MobileSecondaryPageScaffold(
        title: title,
        actions: actionsBuilder?.call(pageCtx) ?? const [],
        footer: footerBuilder?.call(pageCtx),
        child: bodyBuilder(pageCtx),
      ),
    ),
  );
}

class MobileSecondaryPageScaffold extends StatelessWidget {
  const MobileSecondaryPageScaffold({
    super.key,
    required this.title,
    required this.child,
    this.actions = const [],
    this.footer,
    this.scrollable = true,
  });

  final String title;
  final Widget child;
  final List<Widget> actions;
  final Widget? footer;
  final bool scrollable;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final bg = isDark ? tokens.workspaceBg : const Color(0xFFF3F5F8);
    final bottomInset = MediaQuery.viewInsetsOf(context).bottom;

    return ColoredBox(
      color: bg,
      child: SafeArea(
        top: true,
        bottom: true,
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Container(
              height: 52,
              padding: const EdgeInsets.symmetric(horizontal: 10),
              decoration: BoxDecoration(
                color: bg,
                border: Border(
                  bottom: BorderSide(color: tokens.separator),
                ),
              ),
              child: Row(
                children: [
                  GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onTap: () => Navigator.of(context).maybePop(),
                    child: SizedBox(
                      width: 38,
                      height: 38,
                      child: Icon(
                        LucideIcons.chevronLeft,
                        size: 20,
                        color: tokens.textPrimary,
                      ),
                    ),
                  ),
                  const SizedBox(width: 4),
                  Expanded(
                    child: Text(
                      title,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(
                        fontSize: 16.5,
                        fontWeight: FontWeight.w600,
                        color: tokens.textPrimary,
                      ),
                    ),
                  ),
                  ...actions,
                ],
              ),
            ),
            Expanded(
              child: scrollable
                  ? SingleChildScrollView(
                      padding: EdgeInsets.fromLTRB(16, 16, 16, 20 + bottomInset),
                      child: child,
                    )
                  : child,
            ),
            if (footer != null)
              Container(
                padding: EdgeInsets.fromLTRB(16, 10, 16, 12 + bottomInset),
                decoration: BoxDecoration(
                  color: isDark ? tokens.cardBg : const Color(0xFFFFFFFF),
                  border: Border(
                    top: BorderSide(color: tokens.separator),
                  ),
                ),
                child: footer,
              ),
          ],
        ),
      ),
    );
  }
}

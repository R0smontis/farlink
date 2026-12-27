import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show ShadTheme;

import '../../theme/farlink_theme.dart';

/// A Fluent surface inside the existing view. Keep each view's navigator,
/// localization, accent and brightness, including detached session windows.
class WindowsFluent extends StatelessWidget {
  const WindowsFluent({super.key, required this.child});

  final Widget child;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Localizations.override(
      context: context,
      delegates: const [fluent.FluentLocalizations.delegate],
      child: fluent.FluentTheme(
        data: fluent.FluentThemeData(
          brightness: ShadTheme.of(context).brightness,
          accentColor: fluent.ColorExtension(tokens.brandBlue).toAccentColor(),
          fontFamily: farlinkDefaultFontFamily(),
          activeColor: tokens.onBrand,
          inactiveColor: tokens.textPrimary,
        ),
        child: child,
      ),
    );
  }
}

import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

/// Exact palette & surface tokens matched to `wild-remote-codex/04-screenshots/`
/// (`01-home.png`..`09-more-tools.png`) and `05-界面结构.md`.
class FarlinkTokens {
  const FarlinkTokens({
    required this.sidebarBg,
    required this.sidebarSelectedBg,
    required this.sidebarHoverBg,
    required this.workspaceBg,
    required this.cardBg,
    required this.cardHoverBg,
    required this.toolbarTopBg,
    required this.toolbarBottomBg,
    required this.pillBg,
    required this.badgeDarkBg,
    required this.softButtonBg,
    required this.softButtonHoverBg,
    required this.border,
    required this.separator,
    required this.dashedBorder,
    required this.textPrimary,
    required this.textSecondary,
    required this.textMuted,
    required this.brandBlue,
    required this.tileBlue,
    required this.tileGray,
    required this.keycapBg,
    required this.keycapText,
    required this.onlineGreen,
    required this.warning,
    required this.danger,
  });

  final Color sidebarBg;
  final Color sidebarSelectedBg;
  final Color sidebarHoverBg;
  final Color workspaceBg;
  final Color cardBg;
  final Color cardHoverBg;
  final Color toolbarTopBg;
  final Color toolbarBottomBg;
  final Color pillBg;
  final Color badgeDarkBg;
  final Color softButtonBg;
  final Color softButtonHoverBg;
  final Color border;
  final Color separator;
  final Color dashedBorder;
  final Color textPrimary;
  final Color textSecondary;
  final Color textMuted;
  final Color brandBlue;
  final Color tileBlue;
  final Color tileGray;
  final Color keycapBg;
  final Color keycapText;
  final Color onlineGreen;
  final Color warning;
  final Color danger;

  static const light = FarlinkTokens(
    sidebarBg: Color(0xFFF6F6F6),
    sidebarSelectedBg: Color(0xFFDFDFDF),
    sidebarHoverBg: Color(0xFFEBEBEB),
    workspaceBg: Color(0xFFFEFEFE),
    cardBg: Color(0xFFF8F8F8),
    cardHoverBg: Color(0xFFF2F2F3),
    toolbarTopBg: Color(0xFFEEEEEE),
    toolbarBottomBg: Color(0xFFFCFCFC),
    pillBg: Color(0xFFFCFCFC),
    badgeDarkBg: Color(0xFF1B1B1B),
    softButtonBg: Color(0xFFECECED),
    softButtonHoverBg: Color(0xFFE2E2E4),
    border: Color(0xFFE6E6E8),
    separator: Color(0xFFEAEAEA),
    dashedBorder: Color(0xFFE0E0E2),
    textPrimary: Color(0xFF171717),
    textSecondary: Color(0xFF5B5B5B),
    textMuted: Color(0xFF8A8A8E),
    brandBlue: Color(0xFF1677FF),
    tileBlue: Color(0xFF2F80F7),
    tileGray: Color(0xFFAEAEAE),
    keycapBg: Color(0xFFEAF3FF),
    keycapText: Color(0xFF1677FF),
    onlineGreen: Color(0xFF22C55E),
    warning: Color(0xFFD97706),
    danger: Color(0xFFDC2626),
  );

  static const dark = FarlinkTokens(
    sidebarBg: Color(0xFF1E1F23),
    sidebarSelectedBg: Color(0xFF33363E),
    sidebarHoverBg: Color(0xFF292B32),
    workspaceBg: Color(0xFF141518),
    cardBg: Color(0xFF1C1E23),
    cardHoverBg: Color(0xFF23262D),
    toolbarTopBg: Color(0xFF22252C),
    toolbarBottomBg: Color(0xFF1A1C21),
    pillBg: Color(0xFF1E2026),
    badgeDarkBg: Color(0xFF272A32),
    softButtonBg: Color(0xFF282B33),
    softButtonHoverBg: Color(0xFF323640),
    border: Color(0xFF2C2F38),
    separator: Color(0xFF262932),
    dashedBorder: Color(0xFF333742),
    textPrimary: Color(0xFFF3F4F6),
    textSecondary: Color(0xFFB4B8C2),
    textMuted: Color(0xFF818794),
    brandBlue: Color(0xFF3B82F6),
    tileBlue: Color(0xFF3B82F6),
    tileGray: Color(0xFF5E636E),
    keycapBg: Color(0xFF1E3252),
    keycapText: Color(0xFF60A5FA),
    onlineGreen: Color(0xFF22C55E),
    warning: Color(0xFFF59E0B),
    danger: Color(0xFFEF4444),
  );

  static FarlinkTokens of(BuildContext context) {
    final brightness = ShadTheme.of(context).brightness;
    return brightness == Brightness.dark ? dark : light;
  }
}

ShadThemeData buildFarlinkTheme(Brightness brightness) {
  final isDark = brightness == Brightness.dark;
  final scheme = isDark
      ? const ShadZincColorScheme.dark(
          background: Color(0xFF141518),
          foreground: Color(0xFFF3F4F6),
          card: Color(0xFF1C1E23),
          cardForeground: Color(0xFFF3F4F6),
          popover: Color(0xFF1E2026),
          popoverForeground: Color(0xFFF3F4F6),
          primary: Color(0xFF3B82F6),
          primaryForeground: Color(0xFFFFFFFF),
          secondary: Color(0xFF282B33),
          secondaryForeground: Color(0xFFF3F4F6),
          muted: Color(0xFF23262D),
          mutedForeground: Color(0xFF9CA3AF),
          accent: Color(0xFF292B32),
          accentForeground: Color(0xFFF3F4F6),
          destructive: Color(0xFFEF4444),
          destructiveForeground: Color(0xFFFFFFFF),
          border: Color(0xFF2C2F38),
          input: Color(0xFF333742),
          ring: Color(0xFF3B82F6),
        )
      : const ShadZincColorScheme.light(
          background: Color(0xFFFEFEFE),
          foreground: Color(0xFF171717),
          card: Color(0xFFF8F8F8),
          cardForeground: Color(0xFF171717),
          popover: Color(0xFFFEFEFE),
          popoverForeground: Color(0xFF171717),
          primary: Color(0xFF1677FF),
          primaryForeground: Color(0xFFFFFFFF),
          secondary: Color(0xFFECECED),
          secondaryForeground: Color(0xFF171717),
          muted: Color(0xFFF6F6F6),
          mutedForeground: Color(0xFF8A8A8E),
          accent: Color(0xFFEBEBEB),
          accentForeground: Color(0xFF171717),
          destructive: Color(0xFFDC2626),
          destructiveForeground: Color(0xFFFFFFFF),
          border: Color(0xFFE6E6E8),
          input: Color(0xFFDCDCE0),
          ring: Color(0xFF1677FF),
        );

  return ShadThemeData(
    brightness: brightness,
    colorScheme: scheme,
    radius: BorderRadius.circular(8),
  );
}

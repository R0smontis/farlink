import 'dart:io';

import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

String? farlinkDefaultFontFamily() {
  if (Platform.isWindows) return 'Microsoft YaHei UI';
  if (Platform.isMacOS || Platform.isIOS) return '.AppleSystemUIFont';
  return null;
}

List<String> farlinkFontFamilyFallback() {
  if (Platform.isWindows) {
    return const [
      'Microsoft YaHei UI',
      'Microsoft YaHei',
      'Segoe UI',
      'sans-serif',
    ];
  }
  if (Platform.isMacOS || Platform.isIOS) {
    return const [
      'PingFang SC',
      'Hiragino Sans GB',
      'Helvetica Neue',
      'sans-serif',
    ];
  }
  return const [
    'Noto Sans CJK SC',
    'MiSans',
    'HarmonyOS Sans SC',
    'Roboto',
    'sans-serif',
  ];
}

enum FarlinkAccent {
  signalOrange,
  mikuTeal,
  indigo,
  glacierBlue,
  sakuraRose,
  graphite,
}

class FarlinkAccentSpec {
  const FarlinkAccentSpec({
    required this.accent,
    required this.label,
    required this.hex,
    required this.swatchColor,
    required this.lightPrimary,
    required this.lightTile,
    required this.lightKeycapBg,
    required this.lightKeycapText,
    required this.lightOnPrimary,
    required this.darkPrimary,
    required this.darkTile,
    required this.darkKeycapBg,
    required this.darkKeycapText,
    required this.darkOnPrimary,
  });

  final FarlinkAccent accent;
  final String label;
  final String hex;
  final Color swatchColor;
  final Color lightPrimary;
  final Color lightTile;
  final Color lightKeycapBg;
  final Color lightKeycapText;
  final Color lightOnPrimary;
  final Color darkPrimary;
  final Color darkTile;
  final Color darkKeycapBg;
  final Color darkKeycapText;
  final Color darkOnPrimary;
}

const List<FarlinkAccentSpec> kFarlinkAccents = [
  FarlinkAccentSpec(
    accent: FarlinkAccent.signalOrange,
    label: '信号橙',
    hex: '#E66424',
    swatchColor: Color(0xFFE66424),
    lightPrimary: Color(0xFFE66424),
    lightTile: Color(0xFFEF7235),
    lightKeycapBg: Color(0xFFFFF4ED),
    lightKeycapText: Color(0xFFC2410C),
    lightOnPrimary: Color(0xFFFFFFFF),
    darkPrimary: Color(0xFFFB923C),
    darkTile: Color(0xFFF97316),
    darkKeycapBg: Color(0xFF3D1F0D),
    darkKeycapText: Color(0xFFFDBA74),
    darkOnPrimary: Color(0xFF291306),
  ),
  FarlinkAccentSpec(
    accent: FarlinkAccent.mikuTeal,
    label: '苍青',
    hex: '#39C5BB',
    swatchColor: Color(0xFF39C5BB),
    lightPrimary: Color(0xFF39C5BB),
    lightTile: Color(0xFF39C5BB),
    lightKeycapBg: Color(0xFFE6F9F7),
    lightKeycapText: Color(0xFF138A82),
    lightOnPrimary: Color(0xFFFFFFFF),
    darkPrimary: Color(0xFF39C5BB),
    darkTile: Color(0xFF39C5BB),
    darkKeycapBg: Color(0xFF133533),
    darkKeycapText: Color(0xFF5EEAD4),
    darkOnPrimary: Color(0xFF0B2523),
  ),
  FarlinkAccentSpec(
    accent: FarlinkAccent.indigo,
    label: '电光靛',
    hex: '#4F46E5',
    swatchColor: Color(0xFF4F46E5),
    lightPrimary: Color(0xFF4F46E5),
    lightTile: Color(0xFF5B5AF7),
    lightKeycapBg: Color(0xFFEEF2FF),
    lightKeycapText: Color(0xFF4338CA),
    lightOnPrimary: Color(0xFFFFFFFF),
    darkPrimary: Color(0xFF6366F1),
    darkTile: Color(0xFF6366F1),
    darkKeycapBg: Color(0xFF1E1E4A),
    darkKeycapText: Color(0xFFA5B4FC),
    darkOnPrimary: Color(0xFFFFFFFF),
  ),
  FarlinkAccentSpec(
    accent: FarlinkAccent.glacierBlue,
    label: '冰川蓝',
    hex: '#2563EB',
    swatchColor: Color(0xFF2563EB),
    lightPrimary: Color(0xFF2563EB),
    lightTile: Color(0xFF2F74F5),
    lightKeycapBg: Color(0xFFEFF6FF),
    lightKeycapText: Color(0xFF1D4ED8),
    lightOnPrimary: Color(0xFFFFFFFF),
    darkPrimary: Color(0xFF3B82F6),
    darkTile: Color(0xFF3B82F6),
    darkKeycapBg: Color(0xFF172A4D),
    darkKeycapText: Color(0xFF93C5FD),
    darkOnPrimary: Color(0xFFFFFFFF),
  ),
  FarlinkAccentSpec(
    accent: FarlinkAccent.sakuraRose,
    label: '绯樱粉',
    hex: '#E54D7C',
    swatchColor: Color(0xFFE54D7C),
    lightPrimary: Color(0xFFE54D7C),
    lightTile: Color(0xFFEC5A87),
    lightKeycapBg: Color(0xFFFFF0F5),
    lightKeycapText: Color(0xFFBE185D),
    lightOnPrimary: Color(0xFFFFFFFF),
    darkPrimary: Color(0xFFF472B6),
    darkTile: Color(0xFFEC4899),
    darkKeycapBg: Color(0xFF3D1528),
    darkKeycapText: Color(0xFFF9A8D4),
    darkOnPrimary: Color(0xFF2A0B1A),
  ),
  FarlinkAccentSpec(
    accent: FarlinkAccent.graphite,
    label: '石墨黑',
    hex: '#27272A',
    swatchColor: Color(0xFF27272A),
    lightPrimary: Color(0xFF27272A),
    lightTile: Color(0xFF3F3F46),
    lightKeycapBg: Color(0xFFF4F4F5),
    lightKeycapText: Color(0xFF27272A),
    lightOnPrimary: Color(0xFFFFFFFF),
    darkPrimary: Color(0xFFE4E4E7),
    darkTile: Color(0xFFA1A1AA),
    darkKeycapBg: Color(0xFF27272A),
    darkKeycapText: Color(0xFFE4E4E7),
    darkOnPrimary: Color(0xFF18181B),
  ),
];

FarlinkAccentSpec specForAccent(FarlinkAccent accent) =>
    kFarlinkAccents.firstWhere((e) => e.accent == accent);

/// Palette & surface tokens matched to `05-界面结构.md` with selectable accents.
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
    this.onBrand = const Color(0xFFFFFFFF),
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
  final Color onBrand;

  static const light = FarlinkTokens(
    sidebarBg: Color(0xFFF5F6F8),
    sidebarSelectedBg: Color(0xFFE4E6EB),
    sidebarHoverBg: Color(0xFFECEEF2),
    workspaceBg: Color(0xFFFFFFFF),
    cardBg: Color(0xFFF7F8FA),
    cardHoverBg: Color(0xFFF0F2F5),
    toolbarTopBg: Color(0xFFFFFFFF),
    toolbarBottomBg: Color(0xFFFFFFFF),
    pillBg: Color(0xFFFFFFFF),
    badgeDarkBg: Color(0xFF1B1B1B),
    softButtonBg: Color(0xFFECEEF2),
    softButtonHoverBg: Color(0xFFE2E5EB),
    border: Color(0xFFE5E7EB),
    separator: Color(0xFFECEEF2),
    dashedBorder: Color(0xFFD5D9E0),
    textPrimary: Color(0xFF171717),
    textSecondary: Color(0xFF5B5B5B),
    textMuted: Color(0xFF8A8A8E),
    brandBlue: Color(0xFF2563EB),
    tileBlue: Color(0xFF2F74F5),
    tileGray: Color(0xFFAEAEAE),
    keycapBg: Color(0xFFEFF6FF),
    keycapText: Color(0xFF1D4ED8),
    onlineGreen: Color(0xFF22C55E),
    warning: Color(0xFFD97706),
    danger: Color(0xFFDC2626),
    onBrand: Color(0xFFFFFFFF),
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
    keycapBg: Color(0xFF172A4D),
    keycapText: Color(0xFF93C5FD),
    onlineGreen: Color(0xFF22C55E),
    warning: Color(0xFFF59E0B),
    danger: Color(0xFFEF4444),
    onBrand: Color(0xFFFFFFFF),
  );

  FarlinkTokens withAccent(Brightness brightness, FarlinkAccent accent) {
    final spec = specForAccent(accent);
    final isDark = brightness == Brightness.dark;
    return FarlinkTokens(
      sidebarBg: sidebarBg,
      sidebarSelectedBg: sidebarSelectedBg,
      sidebarHoverBg: sidebarHoverBg,
      workspaceBg: workspaceBg,
      cardBg: cardBg,
      cardHoverBg: cardHoverBg,
      toolbarTopBg: toolbarTopBg,
      toolbarBottomBg: toolbarBottomBg,
      pillBg: pillBg,
      badgeDarkBg: badgeDarkBg,
      softButtonBg: softButtonBg,
      softButtonHoverBg: softButtonHoverBg,
      border: border,
      separator: separator,
      dashedBorder: dashedBorder,
      textPrimary: textPrimary,
      textSecondary: textSecondary,
      textMuted: textMuted,
      brandBlue: isDark ? spec.darkPrimary : spec.lightPrimary,
      tileBlue: isDark ? spec.darkTile : spec.lightTile,
      tileGray: tileGray,
      keycapBg: isDark ? spec.darkKeycapBg : spec.lightKeycapBg,
      keycapText: isDark ? spec.darkKeycapText : spec.lightKeycapText,
      onlineGreen: onlineGreen,
      warning: warning,
      danger: danger,
      onBrand: isDark ? spec.darkOnPrimary : spec.lightOnPrimary,
    );
  }

  static FarlinkTokens forPalette(Brightness brightness, FarlinkAccent accent) {
    final base = brightness == Brightness.dark ? dark : light;
    return base.withAccent(brightness, accent);
  }

  static FarlinkTokens of(BuildContext context) {
    final scope = context
        .dependOnInheritedWidgetOfExactType<FarlinkThemeScope>();
    if (scope != null) return scope.tokens;
    final brightness = ShadTheme.of(context).brightness;
    return forPalette(brightness, FarlinkAccent.glacierBlue);
  }

  static FarlinkAccent accentOf(BuildContext context) {
    final scope = context
        .dependOnInheritedWidgetOfExactType<FarlinkThemeScope>();
    return scope?.accent ?? FarlinkAccent.glacierBlue;
  }
}

class FarlinkThemeScope extends InheritedWidget {
  const FarlinkThemeScope({
    super.key,
    required this.tokens,
    required this.accent,
    required super.child,
  });

  final FarlinkTokens tokens;
  final FarlinkAccent accent;

  @override
  bool updateShouldNotify(FarlinkThemeScope oldWidget) =>
      tokens.brandBlue != oldWidget.tokens.brandBlue ||
      tokens.workspaceBg != oldWidget.tokens.workspaceBg ||
      accent != oldWidget.accent;
}

ShadThemeData buildFarlinkTheme(
  Brightness brightness, {
  FarlinkAccent accent = FarlinkAccent.glacierBlue,
  ShadTextTheme? textTheme,
}) {
  final isDark = brightness == Brightness.dark;
  final spec = specForAccent(accent);
  final primary = isDark ? spec.darkPrimary : spec.lightPrimary;
  final onPrimary = isDark ? spec.darkOnPrimary : spec.lightOnPrimary;

  final scheme = isDark
      ? ShadZincColorScheme.dark(
          background: const Color(0xFF141518),
          foreground: const Color(0xFFF3F4F6),
          card: const Color(0xFF1C1E23),
          cardForeground: const Color(0xFFF3F4F6),
          popover: const Color(0xFF1E2026),
          popoverForeground: const Color(0xFFF3F4F6),
          primary: primary,
          primaryForeground: onPrimary,
          secondary: const Color(0xFF282B33),
          secondaryForeground: const Color(0xFFF3F4F6),
          muted: const Color(0xFF23262D),
          mutedForeground: const Color(0xFF9CA3AF),
          accent: const Color(0xFF292B32),
          accentForeground: const Color(0xFFF3F4F6),
          destructive: const Color(0xFFEF4444),
          destructiveForeground: const Color(0xFFFFFFFF),
          border: const Color(0xFF2C2F38),
          input: const Color(0xFF333742),
          ring: primary,
        )
      : ShadZincColorScheme.light(
          background: const Color(0xFFFEFEFE),
          foreground: const Color(0xFF171717),
          card: const Color(0xFFF8F8F8),
          cardForeground: const Color(0xFF171717),
          popover: const Color(0xFFFEFEFE),
          popoverForeground: const Color(0xFF171717),
          primary: primary,
          primaryForeground: onPrimary,
          secondary: const Color(0xFFECECED),
          secondaryForeground: const Color(0xFF171717),
          muted: const Color(0xFFF6F6F6),
          mutedForeground: const Color(0xFF8A8A8E),
          accent: const Color(0xFFEBEBEB),
          accentForeground: const Color(0xFF171717),
          destructive: const Color(0xFFDC2626),
          destructiveForeground: const Color(0xFFFFFFFF),
          border: const Color(0xFFE6E6E8),
          input: const Color(0xFFDCDCE0),
          ring: primary,
        );

  final dialogTheme = ShadDialogTheme(
    radius: BorderRadius.circular(14),
    padding: const EdgeInsets.fromLTRB(22, 20, 22, 18),
    animateIn: const [
      FadeEffect(
        begin: 0.0,
        end: 1.0,
        duration: Duration(milliseconds: 80),
        curve: Curves.easeOutCubic,
      ),
      ScaleEffect(
        begin: Offset(0.97, 0.97),
        end: Offset(1.0, 1.0),
        duration: Duration(milliseconds: 80),
        curve: Curves.easeOutCubic,
      ),
    ],
    animateOut: const [
      FadeEffect(
        begin: 1.0,
        end: 0.0,
        duration: Duration(milliseconds: 55),
        curve: Curves.easeInCubic,
      ),
      ScaleEffect(
        begin: Offset(1.0, 1.0),
        end: Offset(0.98, 0.98),
        duration: Duration(milliseconds: 55),
        curve: Curves.easeInCubic,
      ),
    ],
  );

  final isMobile = Platform.isAndroid || Platform.isIOS;
  // On mobile leave theme offset null so ShadToaster's own safe-area top inset
  // fallback applies to any toast that omits an explicit offset.
  final Offset? toastOffset = isMobile ? null : const Offset(0, 18);
  final toastConstraints = BoxConstraints(
    maxWidth: isMobile ? 356 : 420,
    minWidth: isMobile ? 220 : 260,
  );
  final primaryToastTheme = ShadToastTheme(
    alignment: Alignment.topCenter,
    offset: toastOffset,
    duration: const Duration(seconds: 3),
    constraints: toastConstraints,
    padding: const EdgeInsets.fromLTRB(14, 10, 34, 10),
    radius: BorderRadius.circular(12),
    backgroundColor: isDark ? const Color(0xFF1F222A) : const Color(0xFFFFFFFF),
    border: ShadBorder.all(
      color: isDark ? const Color(0xFF333845) : const Color(0xFFE2E6EE),
      width: 1,
    ),
    shadows: [
      BoxShadow(
        color: Color(isDark ? 0x4D000000 : 0x1F000000),
        blurRadius: 18,
        offset: const Offset(0, 8),
      ),
    ],
    titleStyle: TextStyle(
      fontSize: 13,
      fontWeight: FontWeight.w600,
      color: scheme.foreground,
      fontFamily: farlinkDefaultFontFamily(),
      fontFamilyFallback: farlinkFontFamilyFallback(),
    ),
    descriptionStyle: TextStyle(
      fontSize: 12,
      color: scheme.mutedForeground,
      fontFamily: farlinkDefaultFontFamily(),
      fontFamilyFallback: farlinkFontFamilyFallback(),
    ),
    showCloseIconOnlyWhenHovered: false,
    animateIn: const [
      FadeEffect(
        begin: 0.0,
        end: 1.0,
        duration: Duration(milliseconds: 120),
        curve: Curves.easeOutCubic,
      ),
      SlideEffect(
        begin: Offset(0, -0.35),
        end: Offset.zero,
        duration: Duration(milliseconds: 140),
        curve: Curves.easeOutCubic,
      ),
    ],
    animateOut: const [
      FadeEffect(
        begin: 1.0,
        end: 0.0,
        duration: Duration(milliseconds: 95),
        curve: Curves.easeInCubic,
      ),
      SlideEffect(
        begin: Offset.zero,
        end: Offset(0, -0.25),
        duration: Duration(milliseconds: 95),
        curve: Curves.easeInCubic,
      ),
    ],
  );

  final destructiveToastTheme = ShadToastTheme(
    alignment: Alignment.topCenter,
    offset: toastOffset,
    duration: const Duration(seconds: 4),
    constraints: toastConstraints,
    padding: const EdgeInsets.fromLTRB(14, 10, 34, 10),
    radius: BorderRadius.circular(12),
    backgroundColor: isDark ? const Color(0xFF35191C) : const Color(0xFFFEF2F2),
    border: ShadBorder.all(
      color: isDark ? const Color(0xFF7F1D1D) : const Color(0xFFFECACA),
      width: 1,
    ),
    shadows: [
      BoxShadow(
        color: Color(isDark ? 0x55000000 : 0x22991B1B),
        blurRadius: 18,
        offset: const Offset(0, 8),
      ),
    ],
    titleStyle: TextStyle(
      fontSize: 13,
      fontWeight: FontWeight.w600,
      color: isDark ? const Color(0xFFFCA5A5) : const Color(0xFF991B1B),
      fontFamily: farlinkDefaultFontFamily(),
      fontFamilyFallback: farlinkFontFamilyFallback(),
    ),
    descriptionStyle: TextStyle(
      fontSize: 12,
      color: isDark ? const Color(0xFFFECACA) : const Color(0xFFB91C1C),
      fontFamily: farlinkDefaultFontFamily(),
      fontFamilyFallback: farlinkFontFamilyFallback(),
    ),
    showCloseIconOnlyWhenHovered: false,
    animateIn: const [
      FadeEffect(
        begin: 0.0,
        end: 1.0,
        duration: Duration(milliseconds: 120),
        curve: Curves.easeOutCubic,
      ),
      SlideEffect(
        begin: Offset(0, -0.35),
        end: Offset.zero,
        duration: Duration(milliseconds: 140),
        curve: Curves.easeOutCubic,
      ),
    ],
    animateOut: const [
      FadeEffect(
        begin: 1.0,
        end: 0.0,
        duration: Duration(milliseconds: 95),
        curve: Curves.easeInCubic,
      ),
      SlideEffect(
        begin: Offset.zero,
        end: Offset(0, -0.25),
        duration: Duration(milliseconds: 95),
        curve: Curves.easeInCubic,
      ),
    ],
  );

  return ShadThemeData(
    brightness: brightness,
    colorScheme: scheme,
    radius: BorderRadius.circular(8),
    textTheme: textTheme ?? _buildFarlinkTextTheme(),
    ghostButtonTheme: ShadButtonTheme(
      backgroundColor: scheme.accent.withValues(alpha: 0),
      hoverBackgroundColor: scheme.accent,
    ),
    outlineButtonTheme: ShadButtonTheme(
      backgroundColor: scheme.accent.withValues(alpha: 0),
      hoverBackgroundColor: scheme.accent,
    ),
    popoverTheme: ShadPopoverTheme(
      padding: EdgeInsets.zero,
      decoration: ShadDecoration.none,
      reverseDuration: const Duration(milliseconds: 55),
      effects: const [
        FadeEffect(
          begin: 0.0,
          end: 1.0,
          duration: Duration(milliseconds: 70),
          curve: Curves.easeOutCubic,
        ),
        ScaleEffect(
          begin: Offset(0.98, 0.98),
          end: Offset(1.0, 1.0),
          duration: Duration(milliseconds: 70),
          curve: Curves.easeOutCubic,
        ),
      ],
    ),
    primaryDialogTheme: dialogTheme,
    alertDialogTheme: dialogTheme,
    primaryToastTheme: primaryToastTheme,
    destructiveToastTheme: destructiveToastTheme,
  );
}

ShadTextTheme _buildFarlinkTextTheme() {
  final family = farlinkDefaultFontFamily();
  final fallback = farlinkFontFamilyFallback();
  final base = ShadTextTheme(family: family);
  TextStyle withFallback(TextStyle style) => style.copyWith(
    fontFamily: family,
    fontFamilyFallback: fallback,
  );
  return ShadTextTheme.custom(
    h1Large: withFallback(base.h1Large),
    h1: withFallback(base.h1),
    h2: withFallback(base.h2),
    h3: withFallback(base.h3),
    h4: withFallback(base.h4),
    p: withFallback(base.p),
    blockquote: withFallback(base.blockquote),
    table: withFallback(base.table),
    list: withFallback(base.list),
    lead: withFallback(base.lead),
    large: withFallback(base.large),
    small: withFallback(base.small),
    muted: withFallback(base.muted),
    family: base.family,
  );
}

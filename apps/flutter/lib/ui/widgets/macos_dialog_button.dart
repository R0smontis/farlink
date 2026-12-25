import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

/// A compact button with a larger pointer and keyboard focus target.
class MacDialogButton extends StatelessWidget {
  const MacDialogButton(
    this.label,
    this.onPressed, {
    super.key,
    this.primary = false,
  });

  final String label;
  final VoidCallback? onPressed;
  final bool primary;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final enabled = onPressed != null;
    final filled = primary && enabled;
    final neutral = isDark ? tokens.softButtonHoverBg : const Color(0xFFECECEC);
    final labelColor = enabled || isDark
        ? tokens.textPrimary
        : tokens.textSecondary;
    return ShadButton.ghost(
      enabled: enabled,
      onPressed: onPressed,
      // The 24 pt face sits inside the original 36 pt hit target.
      height: 0,
      padding: const EdgeInsets.symmetric(vertical: 6),
      hoverBackgroundColor: tokens.textPrimary.withValues(alpha: .05),
      pressedBackgroundColor: tokens.textPrimary.withValues(alpha: .10),
      child: Container(
        constraints: const BoxConstraints(minWidth: 72, minHeight: 24),
        padding: const EdgeInsets.symmetric(horizontal: 12),
        decoration: BoxDecoration(
          color: filled ? tokens.brandBlue : neutral,
          borderRadius: BorderRadius.circular(6),
        ),
        child: Center(
          widthFactor: 1,
          heightFactor: 1,
          child: Text(
            label,
            style: TextStyle(
              fontSize: 13,
              height: 1.3,
              fontWeight: FontWeight.w500,
              color: filled ? tokens.onBrand : labelColor,
            ),
          ),
        ),
      ),
    );
  }
}

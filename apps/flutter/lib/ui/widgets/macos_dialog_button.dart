import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

/// The visible face and its feedback share the same 24 pt rounded rectangle.
/// Keep the extra hit area transparent, including when the pointer is down.
class MacDialogButton extends StatefulWidget {
  const MacDialogButton(
    this.label,
    this.onPressed, {
    super.key,
    this.primary = false,
    this.minWidth = 72,
  });

  final String label;
  final VoidCallback? onPressed;
  final bool primary;
  final double minWidth;

  @override
  State<MacDialogButton> createState() => _MacDialogButtonState();
}

class _MacDialogButtonState extends State<MacDialogButton> {
  final _states = ShadStatesController();
  static const _clear = Color(0x00000000);

  @override
  void dispose() {
    _states.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final enabled = widget.onPressed != null;
    final filled = widget.primary && enabled;
    final neutral = dark ? tokens.softButtonHoverBg : const Color(0xFFECECEC);
    final accent = FarlinkTokens.accentOf(context) == FarlinkAccent.glacierBlue
        ? Color(dark ? 0xFF0A84FF : 0xFF007AFF)
        : tokens.brandBlue;
    final base = filled ? accent : neutral;
    final text = filled
        ? tokens.onBrand
        : dark
        ? tokens.textPrimary
        : const Color(0xFF262626);
    return ShadButton.ghost(
      enabled: enabled,
      onPressed: widget.onPressed,
      statesController: _states,
      // Mouse enter/exit owns hover. The touch defaults clear it on tap-up
      // while a stationary desktop pointer is still over the button.
      hoverStrategies: const ShadHoverStrategies(),
      height: 0,
      padding: const EdgeInsets.symmetric(vertical: 6),
      backgroundColor: _clear,
      hoverBackgroundColor: _clear,
      pressedBackgroundColor: _clear,
      child: ValueListenableBuilder(
        valueListenable: _states,
        builder: (context, states, child) {
          final pressed = enabled && states.contains(ShadState.pressed);
          final hovered = enabled && states.contains(ShadState.hovered);
          final overlay = dark && !filled
              ? const Color(0xFFFFFFFF)
              : const Color(0xFF000000);
          final amount = pressed
              ? .14
              : hovered
              ? (filled ? .08 : .04)
              : 0.0;
          return Container(
            constraints: BoxConstraints(
              minWidth: widget.minWidth,
              minHeight: 24,
            ),
            padding: const EdgeInsets.symmetric(horizontal: 9),
            decoration: BoxDecoration(
              color: Color.alphaBlend(overlay.withValues(alpha: amount), base),
              borderRadius: BorderRadius.circular(6),
            ),
            child: child,
          );
        },
        child: Center(
          widthFactor: 1,
          heightFactor: 1,
          child: Text(
            widget.label,
            style: TextStyle(
              fontSize: 13,
              height: 1.3,
              fontWeight: FontWeight.w400,
              color: enabled ? text : tokens.textSecondary,
            ),
          ),
        ),
      ),
    );
  }
}

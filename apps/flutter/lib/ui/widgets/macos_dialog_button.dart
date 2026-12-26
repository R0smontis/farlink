import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

/// Mac dialog buttons stay unchanged on hover. Only the 24 pt face darkens
/// or lightens on press, leaving the extra hit area transparent.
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
    final pressedFace = Color.alphaBlend(
      Color(dark && !filled ? 0x24FFFFFF : 0x24000000),
      base,
    );
    final text = filled
        ? tokens.onBrand
        : dark
        ? tokens.textPrimary
        : const Color(0xFF262626);
    return ShadButton.ghost(
      enabled: enabled,
      onPressed: widget.onPressed,
      statesController: _states,
      height: 0,
      padding: const EdgeInsets.symmetric(vertical: 6),
      backgroundColor: _clear,
      hoverBackgroundColor: _clear,
      pressedBackgroundColor: _clear,
      child: ValueListenableBuilder(
        valueListenable: _states,
        builder: (context, states, child) {
          final pressed = enabled && states.contains(ShadState.pressed);
          return Container(
            constraints: BoxConstraints(
              minWidth: widget.minWidth,
              minHeight: 24,
            ),
            padding: const EdgeInsets.symmetric(horizontal: 9),
            decoration: BoxDecoration(
              color: pressed ? pressedFace : base,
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

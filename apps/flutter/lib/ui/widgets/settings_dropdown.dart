import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';
import 'home_icon.dart';

class SettingsDropdown extends StatefulWidget {
  const SettingsDropdown({
    super.key,
    required this.items,
    required this.selectedIndex,
    required this.onSelected,
    this.width,
    this.compact = false,
    this.useHomeIcons = true,
  }) : assert(items.length > 0);

  final List<String> items;
  final double? width;
  final bool compact;
  final bool useHomeIcons;
  final int selectedIndex;
  final ValueChanged<int> onSelected;

  @override
  State<SettingsDropdown> createState() => _SettingsDropdownState();
}

class _SettingsDropdownState extends State<SettingsDropdown> {
  final _menu = ShadPopoverController();
  final _focus = FocusNode();
  final _highlight = ValueNotifier(0);

  @override
  void dispose() {
    _menu.dispose();
    _focus.dispose();
    _highlight.dispose();
    super.dispose();
  }

  void _toggle() {
    _focus.requestFocus();
    _highlight.value = widget.selectedIndex;
    _menu.toggle();
  }

  void _choose(int i) {
    _menu.hide();
    if (i != widget.selectedIndex) widget.onSelected(i);
  }

  KeyEventResult _key(FocusNode node, KeyEvent event) {
    if (event is KeyUpEvent) return KeyEventResult.ignored;
    final key = event.logicalKey;
    if (key == LogicalKeyboardKey.tab) {
      _menu.hide();
      return KeyEventResult.ignored;
    }
    if (key == LogicalKeyboardKey.escape && _menu.isOpen) {
      _menu.hide();
    } else if (key == LogicalKeyboardKey.enter ||
        key == LogicalKeyboardKey.space) {
      if (event is KeyDownEvent) {
        if (_menu.isOpen) {
          _choose(_highlight.value);
        } else {
          _toggle();
        }
      }
    } else if (key == LogicalKeyboardKey.arrowDown ||
        key == LogicalKeyboardKey.arrowUp) {
      if (!_menu.isOpen) _toggle();
      _highlight.value =
          (_highlight.value + (key == LogicalKeyboardKey.arrowDown ? 1 : -1))
              .clamp(0, widget.items.length - 1);
    } else {
      return KeyEventResult.ignored;
    }
    return KeyEventResult.handled;
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final animate = !MediaQuery.disableAnimationsOf(context);
    final selected = widget.selectedIndex;
    return Focus(
      focusNode: _focus,
      onKeyEvent: _key,
      onFocusChange: (value) {
        if (!value) _menu.hide();
        if (mounted) setState(() {});
      },
      child: ShadPopover(
        controller: _menu,
        anchor: const ShadAnchorAuto(offset: Offset(0, 4)),
        reverseDuration: animate
            ? const Duration(milliseconds: 100)
            : Duration.zero,
        effects: [
          if (animate)
            CustomEffect(
              duration: const Duration(milliseconds: 150),
              curve: Curves.easeOutCubic,
              builder: (_, value, child) => value == 1
                  ? child
                  : Opacity(
                      opacity: value,
                      child: ClipRect(
                        child: Align(
                          alignment: Alignment.topCenter,
                          heightFactor: .55 + value * .45,
                          widthFactor: 1,
                          child: child,
                        ),
                      ),
                    ),
            ),
        ],
        popover: (_) => Container(
          width: widget.width ?? 182,
          padding: const EdgeInsets.all(4),
          decoration: BoxDecoration(
            color: ShadTheme.of(context).brightness == Brightness.dark
                ? tokens.pillBg
                : const Color(0xFFFFFFFF),
            borderRadius: farlinkPanelRadius,
            border: Border.all(color: tokens.border),
            boxShadow: const [
              BoxShadow(
                color: Color(0x1C000000),
                blurRadius: 16,
                offset: Offset(0, 5),
              ),
            ],
          ),
          child: ValueListenableBuilder<int>(
            valueListenable: _highlight,
            builder: (_, highlight, _) => Column(
              mainAxisSize: MainAxisSize.min,
              children: [
                for (var i = 0; i < widget.items.length; i++)
                  MouseRegion(
                    cursor: SystemMouseCursors.click,
                    onEnter: (_) => _highlight.value = i,
                    child: Semantics(
                      selected: i == selected,
                      button: true,
                      child: GestureDetector(
                        behavior: HitTestBehavior.opaque,
                        onTap: () => _choose(i),
                        child: Container(
                          height: 34,
                          decoration: BoxDecoration(
                            color: highlight == i
                                ? tokens.sidebarSelectedBg
                                : null,
                            borderRadius: farlinkCompactButtonRadius,
                          ),
                          child: Row(
                            children: [
                              Container(
                                width: 3,
                                height: 17,
                                decoration: BoxDecoration(
                                  color: i == selected
                                      ? tokens.brandBlue
                                      : null,
                                  borderRadius: BorderRadius.circular(2),
                                ),
                              ),
                              const SizedBox(width: 10),
                              Expanded(
                                child: Text(
                                  widget.items[i],
                                  textAlign: TextAlign.start,
                                  maxLines: 1,
                                  overflow: TextOverflow.ellipsis,
                                  style: TextStyle(
                                    fontSize: 13,
                                    color: tokens.textPrimary,
                                  ),
                                ),
                              ),
                            ],
                          ),
                        ),
                      ),
                    ),
                  ),
              ],
            ),
          ),
        ),
        child: MouseRegion(
          cursor: SystemMouseCursors.click,
          child: Semantics(
            button: true,
            child: GestureDetector(
              onTap: _toggle,
              child: Container(
                width: widget.width ?? 160,
                height: widget.compact ? 24 : 32,
                padding: const EdgeInsets.symmetric(horizontal: 10),
                decoration: BoxDecoration(
                  color: widget.compact ? tokens.cardBg : tokens.workspaceBg,
                  borderRadius: farlinkFieldRadius,
                  border: Border.all(
                    color: _focus.hasFocus ? tokens.brandBlue : tokens.border,
                  ),
                ),
                child: Row(
                  children: [
                    Expanded(
                      child: Text(
                        widget.items[selected],
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: widget.compact ? 12 : 13,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                    if (widget.useHomeIcons)
                      HomeIcon(HomeGlyph.down, size: widget.compact ? 12 : 16, color: tokens.textPrimary)
                    else
                      Icon(LucideIcons.chevronDown, size: 14, color: tokens.textSecondary),
                  ],
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }
}

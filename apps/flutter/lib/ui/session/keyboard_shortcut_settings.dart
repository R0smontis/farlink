import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/foreground_shortcuts.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import '../widgets/settings_dropdown.dart';
import '../widgets/form_dialog.dart';

class KeyboardShortcutSettings extends ConsumerStatefulWidget {
  const KeyboardShortcutSettings({super.key, this.useHomeIcons = false});

  final bool useHomeIcons;

  @override
  ConsumerState<KeyboardShortcutSettings> createState() =>
      _KeyboardShortcutSettingsState();
}

class _KeyboardShortcutSettingsState
    extends ConsumerState<KeyboardShortcutSettings> {
  String? _feedback;

  void _save(ForegroundShortcuts expected, ForegroundShortcuts updated) {
    final saved = ref
        .read(farlinkControllerProvider.notifier)
        .setForegroundShortcuts(updated, expected: expected);
    setState(() => _feedback = saved ? '已保存快捷键设置' : '未能保存，请重新打开设置后重试。');
  }

  Future<void> _edit(
    ForegroundShortcuts current, [
    SessionShortcut? action,
  ]) async {
    final selection = await showShadDialog<ShortcutChord>(
      context: context,
      barrierColor: formBackdrop,
      builder: (_) => _ShortcutCaptureDialog(profile: current, action: action),
    );
    if (mounted && selection != null) {
      _save(
        current,
        action == null
            ? current.addLocal(selection)
            : current.bind(action, selection),
      );
    }
  }

  @override
  Widget build(BuildContext context) {
    final (mobile, reported) = ref.watch(
      farlinkControllerProvider.select(
        (state) =>
            (state.mobileViewer, state.snapshot.local.foregroundShortcuts),
      ),
    );
    final platform = defaultTargetPlatform;
    final available = !mobile && desktopShortcutsAvailable(platform);
    final editable = available && reported != null;
    final current = reported ?? ForegroundShortcuts.defaults;
    final tokens = FarlinkTokens.of(context);
    final order = ref.watch(
      farlinkControllerProvider.select((s) => s.macModifierOrder),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    Widget glyph(HomeGlyph icon, {required double size, Color? color, String? label}) =>
        widget.useHomeIcons
            ? HomeIcon(icon, size: size, color: color, semanticLabel: label)
            : Icon(icon.mobileIcon, size: size, color: color, semanticLabel: label);
    Widget group(
      HomeGlyph icon,
      String title,
      Widget? button,
      List<Widget> rows,
    ) {
      return Container(
        decoration: BoxDecoration(
          color: tokens.cardBg,
          borderRadius: farlinkPanelRadius,
          border: Border.all(color: tokens.border),
        ),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
              child: Row(
                children: [
                  glyph(icon, size: 18, color: tokens.textPrimary),
                  const SizedBox(width: 14),
                  Expanded(
                    child: Text(
                      title,
                      style: TextStyle(
                        color: tokens.textPrimary,
                        fontWeight: FontWeight.w600,
                        fontSize: 14,
                      ),
                    ),
                  ),
                  ?button,
                ],
              ),
            ),
            for (final row in rows) ...[
              Container(height: 1, color: tokens.separator),
              Padding(
                padding: const EdgeInsets.fromLTRB(48, 9, 16, 9),
                child: ConstrainedBox(
                  constraints: const BoxConstraints(minHeight: 32),
                  child: Align(alignment: Alignment.centerLeft, child: row),
                ),
              ),
            ],
          ],
        ),
      );
    }

    Widget button(String label, VoidCallback? onTap) => ShadButton.outline(
      size: ShadButtonSize.sm,
      height: 30,
      enabled: onTap != null,
      onPressed: onTap,
      foregroundColor: onTap == null ? tokens.textMuted : tokens.brandBlue,
      child: Text(
        label,
        style: const TextStyle(fontSize: 12.5, fontWeight: FontWeight.w500),
      ),
    );
    Widget iconButton(String label, HomeGlyph icon, VoidCallback onTap) =>
        ShadButton.ghost(
          key: ValueKey(label),
          width: 30,
          height: 30,
          padding: EdgeInsets.zero,
          onPressed: onTap,
          child: glyph(icon, size: 16, label: label),
        );
    final overridden = SessionShortcut.values.any(
      (a) => current.chord(a) != a.defaultChord,
    );
    void restore() {
      if (SessionShortcut.values.any(
        (a) => current.local.contains(a.defaultChord),
      )) {
        setState(() => _feedback = '默认组合键已被控制端占用，请先移除冲突项。');
        return;
      }
      var profile = current;
      for (final action in SessionShortcut.values) {
        profile = profile.bind(action, action.defaultChord);
      }
      _save(current, profile);
    }

    final names = switch (platform) {
      TargetPlatform.macOS => ['Command', 'Option', 'Control'],
      TargetPlatform.windows => ['Win', 'Alt', 'Ctrl'],
      _ => ['Super', 'Alt', 'Ctrl'],
    };
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      spacing: 10,
      children: [
        group(
          HomeGlyph.keyboard,
          '仅控制端响应的快捷键',
          editable
              ? button(
                  '添加',
                  current.local.length < ForegroundShortcuts.maxLocal
                      ? () => _edit(current)
                      : null,
                )
              : null,
          [
            if (!editable || current.local.isEmpty)
              Text(
                !available
                    ? '当前平台不支持桌面快捷键。'
                    : !editable
                    ? '当前桌面核心不支持保存快捷键设置。'
                    : '当前暂无配置',
                style: TextStyle(color: tokens.textMuted, fontSize: 13),
              ),
            for (final chord in current.local)
              Row(
                children: [
                  Expanded(child: _Keycaps(chord)),
                  if (editable)
                    iconButton(
                      '移除 ${shortcutLabel(chord, platform)}',
                      HomeGlyph.delete,
                      () => _save(current, current.removeLocal(chord)),
                    ),
                ],
              ),
          ],
        ),
        group(
          HomeGlyph.shortcuts,
          '功能快捷键',
          editable ? button('还原默认按键', overridden ? restore : null) : null,
          [
            for (final action in SessionShortcut.values)
              if (action.availableOn(platform))
                Row(
                  children: [
                    Expanded(
                      child: Text(
                        action.label,
                        style: TextStyle(
                          fontSize: 13,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                    const SizedBox(width: 6),
                    Expanded(
                      child: Align(
                        alignment: Alignment.centerRight,
                        child: _Keycaps(current.chord(action)),
                      ),
                    ),
                    if (editable) ...[
                      const SizedBox(width: 6),
                      iconButton(
                        '编辑${action.label}',
                        HomeGlyph.edit,
                        () => _edit(current, action),
                      ),
                    ],
                  ],
                ),
          ],
        ),
        if (available)
          group(
            HomeGlyph.display,
            '远控 macOS 按键映射',
            button(
              '还原默认按键',
              listEquals(order, const [0, 1, 2])
                  ? null
                  : () => ctrl.setMacModifierOrder(const [0, 1, 2]),
            ),
            [
              for (var i = 0; i < names.length; i++)
                Row(
                  children: [
                    Expanded(
                      child: Text(
                        '${names[i]} 键',
                        style: const TextStyle(fontSize: 13),
                      ),
                    ),
                    SettingsDropdown(
                      useHomeIcons: widget.useHomeIcons,
                      items: const ['⌘ Command', '⌥ Option', '⌃ Control'],
                      selectedIndex: order[i],
                      onSelected: (target) {
                        final updated = [...order];
                        updated[order.indexOf(target)] = order[i];
                        updated[i] = target;
                        ctrl.setMacModifierOrder(updated);
                      },
                    ),
                  ],
                ),
            ],
          ),
        if (_feedback case final message?)
          Semantics(
            liveRegion: true,
            child: Text(
              message,
              style: TextStyle(
                fontSize: 12,
                color: message.startsWith('已保存')
                    ? tokens.textSecondary
                    : tokens.danger,
              ),
            ),
          ),
      ],
    );
  }
}

class _Keycaps extends StatelessWidget {
  const _Keycaps(this.chord, {this.large = false});
  final ShortcutChord chord;
  final bool large;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final platform = defaultTargetPlatform;
    return Semantics(
      label: shortcutLabel(chord, platform),
      excludeSemantics: true,
      child: Wrap(
        spacing: large ? 12 : 5,
        runSpacing: 5,
        children: [
          for (final part in shortcutParts(chord, platform))
            Container(
              padding: EdgeInsets.symmetric(
                horizontal: large ? 20 : 8,
                vertical: large ? 12 : 4,
              ),
              decoration: BoxDecoration(
                color: tokens.keycapBg,
                borderRadius: farlinkCompactButtonRadius,
              ),
              child: Text(
                part,
                style: TextStyle(
                  fontSize: large ? 17 : 12.5,
                  fontWeight: FontWeight.w500,
                  color: tokens.keycapText,
                ),
              ),
            ),
        ],
      ),
    );
  }
}

class _ShortcutCaptureDialog extends StatefulWidget {
  const _ShortcutCaptureDialog({required this.profile, this.action});

  final ForegroundShortcuts profile;
  final SessionShortcut? action;

  @override
  State<_ShortcutCaptureDialog> createState() => _ShortcutCaptureDialogState();
}

class _ShortcutCaptureDialogState extends State<_ShortcutCaptureDialog> {
  late final ShortcutChord? _original = widget.action == null
      ? null
      : widget.profile.chord(widget.action!);
  late ShortcutChord? _pending = _original;
  ShortcutChord? _modifiers;
  final _focus = FocusNode();

  @override
  void dispose() {
    _focus.dispose();
    super.dispose();
  }

  String? _error;

  KeyEventResult _capture(FocusNode node, KeyEvent event) {
    if (!node.hasPrimaryFocus) return KeyEventResult.ignored;
    if (event.logicalKey == LogicalKeyboardKey.escape) {
      if (event is KeyDownEvent) Navigator.of(context).pop();
      return KeyEventResult.handled;
    }
    if (event.logicalKey == LogicalKeyboardKey.tab) {
      final keys = HardwareKeyboard.instance;
      if (!keys.isControlPressed && !keys.isAltPressed && !keys.isMetaPressed) {
        return KeyEventResult.ignored; // Tab and Shift+Tab navigate the dialog.
      }
    }
    if (keyboardModifier(event.physicalKey) != 0) {
      final mask = eventChord(event).modifiers;
      setState(
        () => _modifiers = mask == 0 || event is KeyUpEvent
            ? null
            : (modifiers: mask, usage: 0),
      );
      return KeyEventResult.handled;
    }
    if (event is! KeyDownEvent || event.synthesized) {
      return KeyEventResult.handled;
    }
    final platform = defaultTargetPlatform;
    final chord = eventChord(event);
    if (event.logicalKey == LogicalKeyboardKey.backspace &&
        chord.modifiers == 0) {
      setState(() {
        _error = null;
        _pending = null;
        _modifiers = null;
      });
      return KeyEventResult.handled;
    }
    if (platform == TargetPlatform.macOS && keepMacShortcutLocal(chord)) {
      return KeyEventResult.skipRemainingHandlers;
    }
    final error = !validShortcut(chord) || hasAltGr(platform)
        ? '请按 Ctrl、Alt 或 Command / Win 与一个主键的组合。'
        : widget.profile.inUse(chord, except: widget.action)
        ? '此组合键已分配给其他功能或本机例外。'
        : null;
    setState(() {
      _error = error;
      _modifiers = null;
      _pending = error == null ? chord : null;
    });
    return KeyEventResult.handled;
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final valid = _error == null && _pending != null && _pending != _original;
    final reset = _pending != _original || _error != null;
    return FormDialog(
      title: Text(widget.action?.label ?? '添加控制端快捷键'),
      actions: [
        ShadButton(
          backgroundColor: valid ? tokens.brandBlue : tokens.textMuted,
          enabled: valid,
          onPressed: valid ? () => Navigator.of(context).pop(_pending) : null,
          child: const Text('保存'),
        ),
        ShadButton.outline(
          enabled: reset,
          onPressed: reset
              ? () {
                  setState(() {
                    _error = null;
                    _pending = _original;
                    _modifiers = null;
                  });
                  _focus.requestFocus();
                }
              : null,
          child: const Text('重置'),
        ),
        ShadButton.outline(
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
      ],
      child: Focus(
        focusNode: _focus,
        autofocus: true,
        onKeyEvent: _capture,
        child: GestureDetector(
          onTap: _focus.requestFocus,
          child: Container(
            padding: const EdgeInsets.all(12),
            alignment: Alignment.center,
            constraints: const BoxConstraints(minHeight: 96),
            decoration: BoxDecoration(
              borderRadius: farlinkFieldRadius,
              border: Border.all(color: tokens.border),
            ),
            child: Semantics(
              liveRegion: true,
              child: switch (_modifiers ?? _pending) {
                final chord? => _Keycaps(chord, large: true),
                null => Text(
                  _error ?? '请按新的组合键',
                  style: TextStyle(
                    fontSize: 13,
                    color: _error == null ? tokens.textMuted : tokens.danger,
                  ),
                ),
              },
            ),
          ),
        ),
      ),
    );
  }
}

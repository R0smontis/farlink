import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/foreground_shortcuts.dart';
import '../../theme/farlink_theme.dart';

class KeyboardShortcutSettings extends ConsumerStatefulWidget {
  const KeyboardShortcutSettings({super.key});

  @override
  ConsumerState<KeyboardShortcutSettings> createState() =>
      _KeyboardShortcutSettingsState();
}

class _KeyboardShortcutSettingsState
    extends ConsumerState<KeyboardShortcutSettings> {
  String? _feedback;

  void _save(ForegroundShortcuts expected, ForegroundShortcuts updated) {
    final saved = ref.read(farlinkControllerProvider.notifier)
        .setForegroundShortcuts(updated, expected: expected);
    setState(() => _feedback = saved ? '已保存快捷键设置' : '未能保存，请重新打开设置后重试。');
  }

  Future<void> _edit(ForegroundShortcuts current, [SessionShortcut? action]) async {
    final selection = await showShadDialog<ShortcutChord>(
      context: context,
      builder: (_) => _ShortcutCaptureDialog(profile: current, action: action),
    );
    if (mounted && selection != null) {
      _save(current, action == null
          ? current.addLocal(selection)
          : current.bind(action, selection));
    }
  }

  @override
  Widget build(BuildContext context) {
    final (mobile, reported) = ref.watch(farlinkControllerProvider.select(
      (state) => (state.mobileViewer, state.snapshot.local.foregroundShortcuts),
    ));
    final platform = defaultTargetPlatform;
    final available = !mobile && desktopShortcutsAvailable(platform);
    final editable = available && reported != null;
    final current = reported ?? ForegroundShortcuts.defaults;
    final tokens = FarlinkTokens.of(context);
    Text heading(String label) => Text(label, style: TextStyle(
      fontSize: 13.5, fontWeight: FontWeight.w600, color: tokens.textPrimary,
    ));
    Text help(String label) => Text(label, style: TextStyle(
      fontSize: 12, color: tokens.textSecondary,
    ));
    Widget keycap(ShortcutChord chord) => DecoratedBox(
      decoration: BoxDecoration(
        color: tokens.keycapBg,
        borderRadius: BorderRadius.circular(6),
      ),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 3),
        child: Text(shortcutLabel(chord, platform), style: TextStyle(
          fontSize: 12, fontWeight: FontWeight.w600, color: tokens.keycapText,
        )),
      ),
    );

    return Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        heading('仅控制端响应的快捷键'),
        const SizedBox(height: 4),
        if (available)
          help('匹配的组合键仅由控制端处理。系统保留或已被其他应用占用的快捷键可能不会交给 Farlink。'),
        if (available && !editable) help('当前桌面核心不支持保存快捷键设置。'),
        if (editable) ...[
          for (final chord in current.local)
            Row(children: [
              Expanded(child: Align(alignment: Alignment.centerLeft, child: keycap(chord))),
              ShadButton.ghost(
                onPressed: () => _save(current, current.removeLocal(chord)),
                child: Text('移除 ${shortcutLabel(chord, platform)}'),
              ),
            ]),
          Align(
            alignment: Alignment.centerLeft,
            child: ShadButton.outline(
              onPressed: current.local.length < ForegroundShortcuts.maxLocal
                  ? () => _edit(current) : null,
              child: const Text('添加控制端快捷键'),
            ),
          ),
        ],
        const SizedBox(height: 18),
        heading('功能快捷键'),
        const SizedBox(height: 4),
        help(available
            ? '远控画面获得焦点且会话菜单关闭时生效。快捷键按物理键位保存。'
            : '当前平台未提供这些桌面会话快捷键。'),
        if (available) ...[
          const SizedBox(height: 8),
          for (final action in SessionShortcut.values)
            if (action.availableOn(platform))
              Padding(
                padding: const EdgeInsets.symmetric(vertical: 4),
                child: Row(children: [
                  Expanded(child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(action.label, style: TextStyle(
                        fontSize: 13, color: tokens.textPrimary,
                      )),
                      if (action.condition case final condition?) help(condition),
                    ],
                  )),
                  const SizedBox(width: 8),
                  keycap(current.chord(action)),
                  if (editable)
                    Semantics(
                      label: '编辑${action.label}',
                      child: ShadButton.ghost(
                        onPressed: () => _edit(current, action),
                        child: const Text('编辑'),
                      ),
                    ),
                ]),
              ),
          if (editable && current != ForegroundShortcuts.defaults)
            Align(
              alignment: Alignment.centerLeft,
              child: ShadButton.outline(
                onPressed: () => _save(current, ForegroundShortcuts.defaults),
                child: const Text('恢复默认快捷键'),
              ),
            ),
        ],
        if (_feedback case final message?)
          Semantics(liveRegion: true, child: help(message)),
      ],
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
  ShortcutChord? _pending;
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
    if (event is! KeyDownEvent || event.synthesized || keyboardModifier(event.physicalKey) != 0) {
      return KeyEventResult.handled;
    }
    final platform = defaultTargetPlatform;
    final chord = eventChord(event);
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
      _pending = error == null ? chord : null;
    });
    return KeyEventResult.handled;
  }

  @override
  Widget build(BuildContext context) => ShadDialog(
    title: Text(widget.action?.label ?? '添加控制端快捷键'),
    description: const Text('组合键需要由本机系统交给应用。按 Esc 取消。'),
    actions: [
      ShadButton.outline(
        onPressed: () => Navigator.of(context).pop(),
        child: const Text('取消'),
      ),
      ShadButton(
        onPressed: _pending == null ? null : () => Navigator.of(context).pop(_pending),
        child: const Text('保存快捷键'),
      ),
    ],
    child: Focus(
      autofocus: true,
      onKeyEvent: _capture,
      child: Semantics(
        liveRegion: true,
        child: Text(_error ?? (_pending == null
            ? '请按新的组合键'
            : shortcutLabel(_pending!, defaultTargetPlatform))),
      ),
    ),
  );
}

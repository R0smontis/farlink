import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart' show MaxLengthEnforcement;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';
import '../widgets/macos_dialog_button.dart';
import '../widgets/form_dialog.dart';
import '../widgets/home_icon.dart';

class ConnectPasswordDialog extends StatefulWidget {
  const ConnectPasswordDialog({
    super.key,
    required this.targetLabel,
    this.isLan = false,
    this.androidHost = false,
    this.initialViewOnly = false,
    this.viewOnlyLocked = false,
  });

  final String targetLabel;
  final bool isLan;
  final bool androidHost;
  static const androidHostHint =
      '请先让对方在 Android 设备上开启本次被控，确认共享屏幕后才能观看。手势控制需另行授权，旧版可能不支持。';
  final bool initialViewOnly;
  final bool viewOnlyLocked;

  @override
  State<ConnectPasswordDialog> createState() => _ConnectPasswordDialogState();
}

class _ConnectPasswordDialogState extends State<ConnectPasswordDialog> {
  final _pwCtrl = TextEditingController();
  late bool _remember = !widget.androidHost;
  late bool _viewOnly = widget.viewOnlyLocked || widget.initialViewOnly;

  @override
  void dispose() {
    _pwCtrl.dispose();
    super.dispose();
  }

  void _submit() {
    if (widget.androidHost && _pwCtrl.text.trim().isEmpty) return;
    Navigator.of(
      context,
    ).pop((password: _pwCtrl.text, remember: _remember, viewOnly: _viewOnly));
  }

  @override
  Widget build(BuildContext context) {
    return FormDialog(
      title: Text('连接到 ${widget.targetLabel}'),
      description: widget.androidHost
          ? const Text(ConnectPasswordDialog.androidHostHint)
          : null,
      actions: [
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        ShadButton(
          size: ShadButtonSize.sm,
          onPressed: widget.androidHost && _pwCtrl.text.trim().isEmpty
              ? null
              : _submit,
          child: Text(_viewOnly ? '以观看模式连接' : '连接'),
        ),
      ],
      child: Padding(
        padding: const EdgeInsets.symmetric(vertical: 12),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            PasswordInput(
              controller: _pwCtrl,
              autofocus: true,
              placeholder: Text(widget.isLan ? '输入局域网直连密码' : '输入访问密码'),
              onChanged: widget.androidHost ? (_) => setState(() {}) : null,
              onSubmitted: (_) => _submit(),
            ),
            const SizedBox(height: 12),
            Row(
              children: [
                ShadCheckbox(
                  value: _remember,
                  onChanged: (v) => setState(() => _remember = v),
                  label: const Text('记住密码', style: TextStyle(fontSize: 12)),
                ),
                const SizedBox(width: 20),
                ShadCheckbox(
                  enabled: !widget.viewOnlyLocked,
                  value: _viewOnly,
                  onChanged: (v) => setState(() => _viewOnly = v),
                  label: const Text('仅观看模式', style: TextStyle(fontSize: 12)),
                ),
              ],
            ),
          ],
        ),
      ),
    );
  }
}

class RenameDeviceDialog extends StatefulWidget {
  const RenameDeviceDialog({super.key, required this.initialName});

  final String initialName;

  @override
  State<RenameDeviceDialog> createState() => _RenameDeviceDialogState();
}

class _RenameDeviceDialogState extends State<RenameDeviceDialog> {
  late final _ctrl = TextEditingController(text: widget.initialName);
  final _nameFocus = FocusNode();

  @override
  void initState() {
    super.initState();
    if (defaultTargetPlatform == TargetPlatform.macOS ||
        defaultTargetPlatform == TargetPlatform.windows) {
      _ctrl.selection = TextSelection(
        baseOffset: 0,
        extentOffset: _ctrl.text.length,
      );
    }
  }

  @override
  void dispose() {
    _nameFocus.dispose();
    _ctrl.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final mac = defaultTargetPlatform == TargetPlatform.macOS;
    final tokens = FarlinkTokens.of(context);
    if (defaultTargetPlatform == TargetPlatform.windows) {
      return _WindowsRenameDialog(controller: _ctrl, focus: _nameFocus);
    }
    return ShadDialog(
      constraints: mac ? const BoxConstraints(maxWidth: 392) : null,
      closeIcon: mac ? const SizedBox.shrink() : const HomeDialogClose(),
      gap: mac ? 9 : null,
      padding: mac ? const EdgeInsets.fromLTRB(20, 16, 20, 18) : null,
      radius: mac ? BorderRadius.circular(16) : null,
      backgroundColor: mac ? tokens.workspaceBg : null,
      titleTextAlign: mac ? TextAlign.start : null,
      title: Text('修改设备备注', style: mac ? const TextStyle(fontSize: 14) : null),
      actions: [
        if (mac) ...[
          MacDialogButton('取消', () => Navigator.of(context).pop()),
          MacDialogButton(
            '保存更改',
            () => Navigator.of(context).pop(_ctrl.text.trim()),
            primary: true,
          ),
        ] else ...[
          ShadButton.outline(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(context).pop(),
            child: const Text('取消'),
          ),
          ShadButton(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(context).pop(_ctrl.text.trim()),
            child: const Text('保存'),
          ),
        ],
      ],
      child: mac
          ? Column(
              mainAxisSize: MainAxisSize.min,
              children: [
                ShadInput(
                  controller: _ctrl,
                  autofocus: true,
                  placeholder: const Text('设备备注名'),
                  padding: const EdgeInsets.symmetric(
                    horizontal: 6,
                    vertical: 3,
                  ),
                  trailing: ShadIconButton.ghost(
                    icon: Icon(
                      LucideIcons.circleX,
                      size: 14,
                      color: tokens.textMuted,
                      semanticLabel: '清空备注',
                    ),
                    height: 18,
                    width: 18,
                    padding: EdgeInsets.zero,
                    onPressed: _ctrl.clear,
                  ),
                  onSubmitted: (_) =>
                      Navigator.of(context).pop(_ctrl.text.trim()),
                ),
                const SizedBox(height: 3),
                Align(
                  alignment: Alignment.centerLeft,
                  child: Text(
                    '留空可清除备注',
                    style: TextStyle(fontSize: 11, color: tokens.textSecondary),
                  ),
                ),
              ],
            )
          : Padding(
              padding: const EdgeInsets.symmetric(vertical: 12),
              child: ShadInput(
                controller: _ctrl,
                autofocus: true,
                placeholder: const Text('设备备注名'),
                onSubmitted: (_) =>
                    Navigator.of(context).pop(_ctrl.text.trim()),
              ),
            ),
    );
  }
}

class _WindowsRenameDialog extends StatelessWidget {
  const _WindowsRenameDialog({required this.controller, required this.focus});

  static const _limit = 40;
  final TextEditingController controller;
  final FocusNode focus;

  void _save(BuildContext context) {
    if (controller.text.characters.length > _limit) return;
    Navigator.of(context).pop(controller.text.trim());
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Center(
      child: Padding(
        padding: const EdgeInsets.all(12),
        child: Container(
          key: const ValueKey('windows-rename-dialog'),
          width: 448,
          clipBehavior: Clip.antiAlias,
          decoration: BoxDecoration(
            color: tokens.workspaceBg,
            borderRadius: farlinkDialogRadius,
          ),
          child: SingleChildScrollView(
            primary: false,
            child: ValueListenableBuilder(
              valueListenable: controller,
              child: _input(context, tokens),
              builder: (context, value, input) {
                final count = value.text.characters.length;
                return Column(
                  mainAxisSize: MainAxisSize.min,
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    Padding(
                      padding: const EdgeInsets.fromLTRB(24, 24, 24, 20),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          Text(
                            '修改设备名称',
                            style: TextStyle(
                              fontSize: 18,
                              height: 24 / 18,
                              fontWeight: FontWeight.w600,
                              color: tokens.textPrimary,
                            ),
                          ),
                          const SizedBox(height: 14),
                          input!,
                          const SizedBox(height: 6),
                          _hint(tokens, count),
                        ],
                      ),
                    ),
                    _footer(context, tokens, count <= _limit),
                  ],
                );
              },
            ),
          ),
        ),
      ),
    );
  }

  Widget _hint(FarlinkTokens tokens, int count) {
    final style = TextStyle(
      color: count > _limit ? tokens.danger : tokens.textSecondary,
      fontSize: 12,
      height: 1.5,
    );
    return Row(
      children: [
        Expanded(child: Text('最多输入 $_limit 个字符，留空可清除备注', style: style)),
        Text('$count/$_limit', style: style),
      ],
    );
  }

  Widget _input(BuildContext context, FarlinkTokens tokens) {
    return ListenableBuilder(
      listenable: focus,
      builder: (context, child) => Container(
        key: const ValueKey('windows-rename-field'),
        height: 32,
        alignment: Alignment.centerLeft,
        clipBehavior: Clip.antiAlias,
        decoration: BoxDecoration(
          color: tokens.pillBg,
          border: Border.all(color: tokens.border),
          borderRadius: farlinkFieldRadius,
        ),
        foregroundDecoration: BoxDecoration(
          border: Border(
            bottom: BorderSide(
              color: focus.hasFocus ? tokens.brandBlue : tokens.textMuted,
              width: focus.hasFocus ? 2 : 1,
            ),
          ),
        ),
        child: child,
      ),
      child: ShadInput(
        controller: controller,
        focusNode: focus,
        autofocus: true,
        decoration: ShadDecoration.none,
        style: const TextStyle(fontSize: 14),
        padding: const EdgeInsets.only(left: 10, right: 2),
        placeholder: const Text('输入设备名称'),
        maxLength: _limit,
        maxLengthEnforcement: MaxLengthEnforcement.truncateAfterCompositionEnds,
        onSubmitted: (_) => _save(context),
        trailing: ShadIconButton.ghost(
          width: 28,
          height: 28,
          padding: EdgeInsets.zero,
          icon: HomeIcon(
            HomeGlyph.close,
            size: 16,
            color: tokens.textSecondary,
            semanticLabel: '清空设备名称',
          ),
          onPressed: () {
            controller.clear();
            focus.requestFocus();
          },
        ),
      ),
    );
  }

  Widget _footer(BuildContext context, FarlinkTokens tokens, bool valid) {
    return Container(
      color: tokens.cardBg,
      height: 80,
      padding: const EdgeInsets.all(24),
      child: Row(
        children: [
          Expanded(
            child: ShadButton(
              height: 32,
              padding: EdgeInsets.zero,
              enabled: valid,
              onPressed: () => _save(context),
              child: const Text('保存更改'),
            ),
          ),
          const SizedBox(width: 8),
          Expanded(
            child: ShadButton.outline(
              height: 32,
              padding: EdgeInsets.zero,
              backgroundColor: tokens.pillBg,
              foregroundColor: tokens.textPrimary,
              onPressed: () => Navigator.of(context).pop(),
              child: const Text('取消'),
            ),
          ),
        ],
      ),
    );
  }
}

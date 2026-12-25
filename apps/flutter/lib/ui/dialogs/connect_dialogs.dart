import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';
import '../widgets/form_dialog.dart';
import '../widgets/home_icon.dart';

class ConnectPasswordDialog extends StatefulWidget {
  const ConnectPasswordDialog({
    super.key,
    required this.targetLabel,
    this.initialViewOnly = false,
    this.viewOnlyLocked = false,
  });

  final String targetLabel;
  final bool initialViewOnly;
  final bool viewOnlyLocked;

  @override
  State<ConnectPasswordDialog> createState() => _ConnectPasswordDialogState();
}

class _ConnectPasswordDialogState extends State<ConnectPasswordDialog> {
  final _pwCtrl = TextEditingController();
  bool _remember = true;
  late bool _viewOnly = widget.viewOnlyLocked || widget.initialViewOnly;

  @override
  void dispose() {
    _pwCtrl.dispose();
    super.dispose();
  }

  void _submit() {
    Navigator.of(
      context,
    ).pop((password: _pwCtrl.text, remember: _remember, viewOnly: _viewOnly));
  }

  @override
  Widget build(BuildContext context) {
    return FormDialog(
      title: Text('连接到 ${widget.targetLabel}'),
      actions: [
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        ShadButton(
          size: ShadButtonSize.sm,
          onPressed: _submit,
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
              placeholder: const Text('输入访问密码'),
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

class LanConnectDialog extends StatefulWidget {
  const LanConnectDialog({super.key});

  @override
  State<LanConnectDialog> createState() => _LanConnectDialogState();
}

class _LanConnectDialogState extends State<LanConnectDialog> {
  final _addrCtrl = TextEditingController();
  final _portCtrl = TextEditingController(text: '52888');
  final _pwCtrl = TextEditingController();
  bool _remember = true;
  bool _viewOnly = false;
  String? _inputError;

  @override
  void dispose() {
    _addrCtrl.dispose();
    _portCtrl.dispose();
    _pwCtrl.dispose();
    super.dispose();
  }

  void _submit() {
    final addr = _addrCtrl.text.trim();
    final portText = _portCtrl.text.trim();
    final port = portText.isEmpty ? 52888 : int.tryParse(portText);
    if (addr.isEmpty || port == null || port < 1 || port > 65535) {
      setState(() => _inputError = addr.isEmpty ? '请输入 IP 地址' : '端口须为 1–65535');
      return;
    }
    Navigator.of(context).pop((
      address: addr,
      port: port,
      password: _pwCtrl.text,
      remember: _remember,
      viewOnly: _viewOnly,
    ));
  }

  @override
  Widget build(BuildContext context) {
    return FormDialog(
      title: const Text('局域网 / IP 直连'),
      actions: [
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        ShadButton(
          size: ShadButtonSize.sm,
          onPressed: _submit,
          child: const Text('连接'),
        ),
      ],
      child: Padding(
        padding: const EdgeInsets.symmetric(vertical: 12),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Row(
              children: [
                Expanded(
                  flex: 3,
                  child: ShadInput(
                    controller: _addrCtrl,
                    autofocus: true,
                    placeholder: const Text('IPv4 / IPv6 地址'),
                    onSubmitted: (_) => _submit(),
                  ),
                ),
                const SizedBox(width: 8),
                Expanded(
                  child: ShadInput(
                    controller: _portCtrl,
                    placeholder: const Text('端口'),
                    onSubmitted: (_) => _submit(),
                  ),
                ),
              ],
            ),
            const SizedBox(height: 10),
            if (_inputError case final error?) ...[
              Align(
                alignment: Alignment.centerLeft,
                child: Text(
                  error,
                  style: TextStyle(
                    color: ShadTheme.of(context).colorScheme.destructive,
                  ),
                ),
              ),
              const SizedBox(height: 8),
            ],
            PasswordInput(
              controller: _pwCtrl,
              placeholder: const Text('访问密码（同账号 / 已信任设备可留空）'),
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

  @override
  void initState() {
    super.initState();
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      _ctrl.selection = TextSelection(
        baseOffset: 0,
        extentOffset: _ctrl.text.length,
      );
    }
  }

  @override
  void dispose() {
    _ctrl.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final mac = defaultTargetPlatform == TargetPlatform.macOS;
    final tokens = FarlinkTokens.of(context);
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
        ShadButton.outline(
          size: ShadButtonSize.sm,
          height: mac ? 26 : null,
          width: mac ? 72 : null,
          backgroundColor: mac ? tokens.softButtonBg : null,
          foregroundColor: mac ? tokens.textPrimary : null,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        ShadButton(
          size: ShadButtonSize.sm,
          height: mac ? 26 : null,
          width: mac ? 80 : null,
          padding: mac ? EdgeInsets.zero : null,
          onPressed: () => Navigator.of(context).pop(_ctrl.text.trim()),
          child: Text(mac ? '保存更改' : '保存'),
        ),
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
                DefaultTextStyle(
                  style: TextStyle(fontSize: 11, color: tokens.textSecondary),
                  child: Row(
                    children: [
                      const Expanded(child: Text('留空可清除备注')),
                      ValueListenableBuilder<TextEditingValue>(
                        valueListenable: _ctrl,
                        builder: (_, value, _) =>
                            Text('${value.text.characters.length} 个字符'),
                      ),
                    ],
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

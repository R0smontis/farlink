import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_ffi.dart';

Future<void> showSessionToolsDialog(
  BuildContext context, {
  required String remoteId,
  required bool displayModes,
}) => showShadDialog<void>(
  context: context,
  builder: (_) =>
      _SessionToolsDialog(remoteId: remoteId, displayModes: displayModes),
);

class _SessionToolsDialog extends StatefulWidget {
  const _SessionToolsDialog({
    required this.remoteId,
    required this.displayModes,
  });

  final String remoteId;
  final bool displayModes;

  @override
  State<_SessionToolsDialog> createState() => _SessionToolsDialogState();
}

class _SessionToolsDialogState extends State<_SessionToolsDialog> {
  final _local = TextEditingController();
  final _remote = TextEditingController();
  Timer? _refresh;
  Map<String, dynamic>? _data;
  String? _error;

  @override
  void initState() {
    super.initState();
    _data = _command(widget.displayModes ? 'display_modes' : 'ports');
    _refresh = Timer.periodic(
      const Duration(milliseconds: 700),
      (_) => _readback(),
    );
  }

  @override
  void dispose() {
    _refresh?.cancel();
    _local.dispose();
    _remote.dispose();
    super.dispose();
  }

  Map<String, dynamic>? _command(
    String op, [
    Map<String, dynamic> fields = const {},
  ]) => FarlinkCoreFfi.activeInstance?.sessionTool(widget.remoteId, {
    'op': op,
    ...fields,
  });

  void _readback() {
    final next = _command(widget.displayModes ? 'display_modes' : 'ports');
    if (mounted) setState(() => _data = next);
  }

  String _message(String? code) => switch (code) {
    null => '当前客户端不支持此功能',
    'session_not_allowed' => '需要处于可操作的已连接会话',
    'display_unavailable' => '被控端未提供此显示屏的分辨率列表',
    'invalid_display_mode' => '被控端不支持该分辨率',
    'display_busy' => '正在等待被控端确认',
    'invalid_port' => '端口须为 1–65535',
    'port_rule_not_found' => '此规则已移除',
    'send_failed' => '无法将请求发送给被控端',
    _ => '操作失败：$code',
  };

  void _apply(String op, Map<String, dynamic> fields) {
    final result = _command(op, fields);
    setState(
      () => _error = result?['ok'] == true
          ? null
          : _message(result?['error'] as String?),
    );
    _readback();
  }

  void _addPort() {
    final local = int.tryParse(_local.text.trim());
    final remote = int.tryParse(_remote.text.trim());
    if (local == null ||
        remote == null ||
        local < 1 ||
        remote < 1 ||
        local > 65535 ||
        remote > 65535) {
      setState(() => _error = _message('invalid_port'));
      return;
    }
    _apply('add_port', {'local_port': local, 'remote_port': remote});
  }

  List<Widget> _modes(Map<String, dynamic> data) {
    final current = data['current'] as List<dynamic>;
    final pending = data['pending'] == true;
    return [
      if (pending) const Text('等待被控端确认…'),
      if (data['failed'] == true) const Text('被控端未能切换到请求的分辨率'),
      for (final mode in (data['modes'] as List<dynamic>).cast<List<dynamic>>())
        ShadButton.ghost(
          mainAxisAlignment: MainAxisAlignment.start,
          enabled: !pending,
          onPressed: () =>
              _apply('set_display_mode', {'width': mode[0], 'height': mode[1]}),
          leading: SizedBox(
            width: 18,
            child: mode[0] == current[0] && mode[1] == current[1]
                ? const Icon(LucideIcons.check, size: 16)
                : null,
          ),
          child: Text('${mode[0]} × ${mode[1]}'),
        ),
    ];
  }

  List<Widget> _ports(Map<String, dynamic> data) {
    final admitted = data['admitted'] == true;
    final rules = (data['rules'] as List<dynamic>).cast<Map<String, dynamic>>();
    return [
      if (!admitted) const Text('端口映射要求对端支持且会话已加密'),
      if (admitted) ...[
        Row(
          children: [
            Expanded(
              child: ShadInput(
                controller: _local,
                keyboardType: TextInputType.number,
                inputFormatters: [FilteringTextInputFormatter.digitsOnly],
                placeholder: const Text('本机端口'),
              ),
            ),
            const SizedBox(width: 8),
            Expanded(
              child: ShadInput(
                controller: _remote,
                keyboardType: TextInputType.number,
                inputFormatters: [FilteringTextInputFormatter.digitsOnly],
                placeholder: const Text('远端端口'),
              ),
            ),
            const SizedBox(width: 8),
            ShadButton(
              size: ShadButtonSize.sm,
              onPressed: _addPort,
              child: const Text('添加'),
            ),
          ],
        ),
        if (rules.isNotEmpty) Text('活动连接：${data['active_connections']}'),
      ],
      for (final rule in rules)
        Row(
          children: [
            Expanded(
              child: Text('${rule['local_port']} → ${rule['remote_port']}'),
            ),
            ShadButton.ghost(
              size: ShadButtonSize.sm,
              onPressed: () =>
                  _apply('remove_port', {'local_port': rule['local_port']}),
              child: const Text('移除'),
            ),
          ],
        ),
      if (data['error'] case final String error
          when error.isNotEmpty && _error == null)
        Text(_message(error)),
    ];
  }

  @override
  Widget build(BuildContext context) {
    final data = _data;
    return ShadDialog(
      title: Text(widget.displayModes ? '显示分辨率' : '端口映射'),
      actions: [
        ShadButton.outline(
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('关闭'),
        ),
      ],
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxHeight: 340, maxWidth: 420),
        child: SingleChildScrollView(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              if (data?['ok'] == true)
                ...(widget.displayModes ? _modes(data!) : _ports(data!))
              else
                Text(_message(data?['error'] as String?)),
              if (_error case final error?)
                Text(
                  error,
                  style: TextStyle(
                    color: ShadTheme.of(context).colorScheme.destructive,
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

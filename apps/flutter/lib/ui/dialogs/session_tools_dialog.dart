import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_ffi.dart';

typedef _SessionTool = Map<String, dynamic>? Function(
  String remoteId,
  Map<String, dynamic> request,
);

final sessionDisplayToolProvider = Provider<_SessionTool>(
  (_) =>
      (id, request) => FarlinkCoreFfi.activeInstance?.sessionTool(id, request),
);

Future<void> showSessionToolsDialog(
  BuildContext context, {
  required String remoteId,
  required bool displayModes,
  int? selectedDisplay,
}) async {
  ValueNotifier<bool>? binding;
  ProviderSubscription<bool>? subscription;
  if (displayModes) {
    final container = ProviderScope.containerOf(context, listen: false);
    final selection = farlinkControllerProvider.select((state) {
      final session = state.activeSession;
      return !state.mobileViewer &&
          state.snapshot.coreLoaded &&
          state.activeSessionId == remoteId &&
          session != null &&
          session.remoteId == remoteId &&
          session.selectedDisplay == selectedDisplay &&
          session.isConnected &&
          !session.watchOnly &&
          !session.viewOnlyLocked;
    });
    final valid = binding = ValueNotifier(container.read(selection));
    // Retire the dialog even if the same peer/slot comes back before a repaint.
    subscription = container.listen(selection, (_, same) {
      if (!same) valid.value = false;
    });
  }

  try {
    await showShadDialog<void>(
      context: context,
      builder: (_) =>
          _SessionToolsDialog(remoteId: remoteId, displayBinding: binding),
    );
  } finally {
    subscription?.close();
    if (binding != null) {
      binding.value = false;
      binding.dispose();
    }
  }
}

typedef _DisplayMode = ({int width, int height});

class _DisplayModes {
  const _DisplayModes(this.current, this.modes, this.pending, this.failed);

  final _DisplayMode current;
  final List<_DisplayMode> modes;
  final bool pending;
  final bool failed;

  static _DisplayMode? _size(Object? raw) {
    if (raw is! List || raw.length != 2) return null;
    final w = raw[0];
    final h = raw[1];
    if (w is! int || h is! int || w < 1 || h < 1 || w > 32768 || h > 32768) {
      return null;
    }
    return (width: w, height: h);
  }

  static _DisplayModes? parse(Map<String, dynamic>? response) {
    if (response?['ok'] != true) return null;
    final current = _size(response!['current']);
    final list = response['modes'];
    final pending = response['pending'];
    final failed = response['failed'];
    // Match the wire inventory size bound; never synthesize a mode from video
    // dimensions or a missing/malformed response from an older core.
    if (current == null ||
        list is! List ||
        list.length > 256 ||
        pending is! bool ||
        failed is! bool) {
      return null;
    }
    final modes = <_DisplayMode>{};
    for (final raw in list) {
      final mode = _size(raw);
      if (mode == null) return null;
      modes.add(mode);
    }
    return _DisplayModes(current, modes.toList(), pending, failed);
  }
}

class _SessionToolsDialog extends ConsumerStatefulWidget {
  const _SessionToolsDialog({
    required this.remoteId,
    required this.displayBinding,
  });

  final String remoteId;
  final ValueNotifier<bool>? displayBinding;
  bool get displayModes => displayBinding != null;

  @override
  ConsumerState<_SessionToolsDialog> createState() =>
      _SessionToolsDialogState();
}

class _SessionToolsDialogState extends ConsumerState<_SessionToolsDialog> {
  final _local = TextEditingController();
  final _remote = TextEditingController();
  Timer? _refresh;
  Map<String, dynamic>? _data;
  String? _error;

  @override
  void initState() {
    super.initState();
    widget.displayBinding?.addListener(_retireDisplayBinding);
    _data = _command(widget.displayModes ? 'display_modes' : 'ports');
    if (widget.displayModes && !_shouldPollDisplayModes) return;
    _refresh = Timer.periodic(
      const Duration(milliseconds: 700),
      (_) => _readback(),
    );
  }

  @override
  void dispose() {
    _refresh?.cancel();
    widget.displayBinding?.removeListener(_retireDisplayBinding);
    _local.dispose();
    _remote.dispose();
    super.dispose();
  }

  bool get _displayBindingValid => widget.displayBinding?.value == true;

  bool get _shouldPollDisplayModes =>
      _displayBindingValid && _data != null && _data?['error'] != 'unsupported';

  void _retireDisplayBinding() {
    if (_displayBindingValid) return;
    _refresh?.cancel();
    if (mounted) setState(() => _data = null);
  }

  Map<String, dynamic>? _command(
    String op, [
    Map<String, dynamic> fields = const {},
  ]) {
    final request = <String, dynamic>{'op': op, ...fields};
    if (widget.displayModes) {
      return _displayBindingValid
          ? ref.read(sessionDisplayToolProvider)(widget.remoteId, request)
          : null;
    }
    return FarlinkCoreFfi.activeInstance?.sessionTool(widget.remoteId, request);
  }

  void _readback() {
    final next = _command(widget.displayModes ? 'display_modes' : 'ports');
    if (!mounted) return;
    setState(() => _data = next);
    if (widget.displayModes && !_shouldPollDisplayModes) _refresh?.cancel();
  }

  String _message(String? code) => switch (code) {
    null => '当前客户端不支持此功能',
    'session_not_allowed' => '需要处于可操作的已连接会话',
    'display_unavailable' => '被控端未提供此显示屏的分辨率列表',
    'unsupported' => '当前客户端不支持此功能',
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

  void _applyDisplayMode(_DisplayMode mode, _DisplayModes shown) {
    if (!_displayBindingValid ||
        ModalRoute.of(context)?.isCurrent != true ||
        shown.pending ||
        mode == shown.current) {
      return;
    }
    final response = _command('display_modes');
    if (!mounted || !_displayBindingValid) return;
    final fresh = _DisplayModes.parse(response);
    if (fresh == null ||
        fresh.pending ||
        fresh.current != shown.current ||
        !listEquals(fresh.modes, shown.modes)) {
      setState(() {
        _data = response;
        _error = fresh != null && !fresh.pending ? '分辨率列表已更新，请重新选择' : null;
      });
      return;
    }

    // This is the legacy picker action, not an optimistic UI preference.
    // Leave the checkmark on the last host readback until it changes.
    _apply('set_display_mode', {'width': mode.width, 'height': mode.height});
  }

  List<Widget> _modes(Map<String, dynamic>? data) {
    if (!_displayBindingValid) {
      return const [Text('会话或显示屏已变更，请重新打开分辨率管理')];
    }
    final inventory = _DisplayModes.parse(data);
    if (inventory == null) {
      if (data?['ok'] == true) {
        return const [Text('被控端分辨率列表不可用')];
      }
      final error = data?['error'];
      return [Text(_message(error is String ? error : null))];
    }
    final current = inventory.current;
    return [
      Text('当前分辨率：${current.width} × ${current.height}'),
      if (inventory.pending) const Text('等待被控端确认…'),
      if (inventory.failed) const Text('被控端未能切换到请求的分辨率'),
      if (inventory.modes.isEmpty) const Text('被控端未提供可选分辨率'),
      for (final mode in inventory.modes)
        Semantics(
          selected: mode == current,
          child: ShadButton.ghost(
            mainAxisAlignment: MainAxisAlignment.start,
            enabled: !inventory.pending && mode != current,
            onPressed: () => _applyDisplayMode(mode, inventory),
            leading: SizedBox(
              width: 18,
              child: mode == current
                  ? const Icon(LucideIcons.check, size: 16)
                  : null,
            ),
            child: Text('${mode.width} × ${mode.height}'),
          ),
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
              if (widget.displayModes)
                ..._modes(data)
              else if (data?['ok'] == true)
                ..._ports(data!)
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

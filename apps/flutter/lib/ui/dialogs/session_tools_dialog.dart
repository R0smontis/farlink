import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_ffi.dart';

import '../../core/session_displays.dart';

Future<void> showSessionToolsDialog(
  BuildContext context, {
  required String remoteId,
  required bool displayModes,
  SessionDisplays? displays,
  bool scale = false,
}) async {
  ValueNotifier<bool>? binding;
  ProviderSubscription<bool>? subscription;
  if (displayModes && displays != null) {
    final container = ProviderScope.containerOf(context, listen: false);
    final selection = farlinkControllerProvider.select((state) {
      final session = state.activeSession;
      return !state.mobileViewer &&
          state.snapshot.coreLoaded &&
          state.activeSessionId == remoteId &&
          session != null &&
          session.remoteId == remoteId &&
          session.displays.binding == displays.binding &&
          session.displays.revision == displays.revision &&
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
      builder: (_) => _SessionToolsDialog(
        remoteId: remoteId,
        displayBinding: binding,
        displays: displayModes ? displays : null,
        scale: scale,
      ),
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
  const _DisplayModes(this.current, this.modes, this.pending, this.failed,
      this.failedScale, this.scale, this.scales, {
      this.canFollow, this.following = false, this.followLocalSize,
      this.followError = '', this.canRestore, this.followingHost = false,
      this.failedRestore = false,
  });

  final _DisplayMode current;
  final List<_DisplayMode> modes;
  final bool pending;
  final bool failed;
  final bool failedScale;
  final int? scale;
  final List<int> scales;
  final bool? canFollow;
  final bool following;
  final SessionDisplaySize? followLocalSize;
  final String followError;
  final bool? canRestore;
  final bool followingHost;
  final bool failedRestore;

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
    final scale = response['scale_percent'];
    final rawScales = response['scales'];
    final effectiveScale = scale is int && scale >= 25 && scale <= 500 ? scale : null;
    final scales = <int>{};
    if (effectiveScale != null && rawScales is List && rawScales.length <= 32 &&
        rawScales.every((value) => value is int && value >= 25 && value <= 500)) {
      scales.addAll(rawScales.cast<int>());
    }
    final canFollow = response['can_follow'];
    final canRestore = response['can_restore'];
    final localSize = parseSessionDisplaySize(response['follow_local_size']);
    return _DisplayModes(current, modes.toList(), pending, failed,
        response['failed_scale'] == true, effectiveScale, scales.toList(),
        canFollow: canFollow is bool ? canFollow : null,
        following: canFollow is bool && response['following'] == true && localSize != null,
        followLocalSize: localSize,
        followError: response['follow_error'] is String ? response['follow_error'] as String : '',
        canRestore: canRestore is bool ? canRestore : null,
        followingHost: canRestore is bool && response['following_host'] == true,
        failedRestore: response['failed_restore'] == true);
  }
}

class _SessionToolsDialog extends ConsumerStatefulWidget {
  const _SessionToolsDialog({
    required this.remoteId,
    required this.displayBinding,
    required this.displays,
    required this.scale,
  });

  final String remoteId;
  final ValueNotifier<bool>? displayBinding;
  final SessionDisplays? displays;
  final bool scale;
  bool get displayModes => displays != null;

  @override
  ConsumerState<_SessionToolsDialog> createState() =>
      _SessionToolsDialogState();
}

class _SessionToolsDialogState extends ConsumerState<_SessionToolsDialog> {
  final _local = TextEditingController();
  final _remote = TextEditingController();
  Timer? _refresh;
  Map<String, dynamic>? _data;
  List<SessionDisplaySource> _screens = const [];
  SessionDisplaySource? _target;
  String? _error;

  @override
  void initState() {
    super.initState();
    widget.displayBinding?.addListener(_retireDisplayBinding);
    if (widget.displays case final displays?) {
      _screens = displays.sources.where((source) => source.modeKey != null).toList();
      final active = displays.active;
      _target = active?.modeKey != null ? active : _screens.firstOrNull;
    }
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
      final displays = widget.displays!;
      final target = _target;
      final key = target?.modeKey;
      if (!_displayBindingValid || target == null || key == null) return null;
      final identity = displays.target(target, key);
      final response = ref.read(sessionDisplayToolProvider)(widget.remoteId, {...request, ...identity});
      if (op == 'display_modes' && response?['ok'] == true &&
          identity.entries.any((entry) => response![entry.key] != entry.value)) {
        return const {'ok': false, 'error': 'display_replaced'};
      }
      return response;
    }
    return FarlinkCoreFfi.activeInstance?.sessionTool(widget.remoteId, request);
  }

  void _readback() {
    final next = _command(widget.displayModes ? 'display_modes' : 'ports');
    if (!mounted) return;
    setState(() => _data = next);
    if (widget.displayModes && !_shouldPollDisplayModes) _refresh?.cancel();
  }

  String _message(Object? code) => switch (code) {
    'invalid_port' => '端口须为 1–65535',
    'port_rule_not_found' => '此规则已移除',
    _ when widget.displayModes || code == null || code == 'unsupported' =>
      sessionDisplayActionError(code),
    _ => '操作失败：$code',
  };

  void _apply(String op, Map<String, dynamic> fields) {
    final result = _command(op, fields);
    setState(
      () => _error = result?['ok'] == true
          ? null
          : _message(result?['error']),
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

  void _chooseScreen(int? id) {
    final target = widget.displays?.byId(id);
    if (!_displayBindingValid || target?.modeKey == null || _target == target) return;
    _target = target;
    _error = null;
    _readback();
  }

  void _applyDisplayChoice(_DisplayModes shown, SessionDisplaySource target,
      { _DisplayMode? mode, int? scale }) {
    if (!_displayBindingValid || target != _target ||
        ModalRoute.of(context)?.isCurrent != true || shown.pending) {
      return;
    }
    final response = _command('display_modes');
    if (!mounted || !_displayBindingValid) return;
    final fresh = _DisplayModes.parse(response);
    if (fresh == null || fresh.pending || fresh.current != shown.current ||
        (scale != null
            ? fresh.scale != shown.scale || !listEquals(fresh.scales, shown.scales)
            : !listEquals(fresh.modes, shown.modes))) {
      setState(() {
        _data = response;
        _error = fresh != null && !fresh.pending
            ? (scale == null ? '分辨率列表已更新，请重新选择' : '显示缩放列表已更新，请重新选择')
            : null;
      });
      return;
    }
    if (mode != null && (mode != fresh.current || fresh.following) && fresh.modes.contains(mode)) {
      _apply('set_display_mode', {'width': mode.width, 'height': mode.height});
    } else if (scale != null && scale != fresh.scale && fresh.scales.contains(scale)) {
      _apply('set_display_scale', {'scale_percent': scale});
    }
  }

  void _applyFollowChoice(_DisplayModes shown, SessionDisplaySource target,
      {bool host = false}) {
    if (!_displayBindingValid || target != _target || shown.pending ||
        ModalRoute.of(context)?.isCurrent != true) {
      return;
    }
    final response = _command('display_modes');
    if (!mounted || !_displayBindingValid) return;
    final fresh = _DisplayModes.parse(response);
    if (fresh == null || fresh.pending || fresh.following != shown.following ||
        fresh.followingHost != shown.followingHost ||
        (host ? fresh.canRestore != true : fresh.canFollow == null ||
            (!fresh.following && fresh.canFollow != true))) {
      setState(() => _data = response);
      return;
    }
    if (host) {
      if (!fresh.followingHost) _apply('follow_host_mode', const {});
    } else if (fresh.following) {
      _apply('stop_display_follow', const {});
    } else {
      final size = View.of(context).display.size;
      final local = parseSessionDisplaySize([size.width.round(), size.height.round()]);
      if (local == null) {
        setState(() => _error = _message('local_display_unavailable'));
        return;
      }
      _apply('follow_display_mode', {
        'local_width': local.width, 'local_height': local.height,
      });
    }
  }

  String _screenLabel(SessionDisplaySource source) {
    final name = source.name.isEmpty ? '' : ' · ${source.name}';
    final kind = source.isVirtual == true ? '（虚拟）' : '';
    return '${source.label}$kind$name';
  }

  List<Widget> _modes(Map<String, dynamic>? data) {
    if (!_displayBindingValid) {
      return const [Text('会话或显示屏已变更，请重新打开显示设置')];
    }
    final target = _target;
    if (target == null) return const [Text('被控端未提供系统显示模式')];
    final inventory = _DisplayModes.parse(data);
    final scale = inventory?.scale;
    final current = inventory?.current;
    Widget choice(String label, bool selected, VoidCallback activate,
        {bool available = true, bool toggle = false}) => Semantics(
      selected: selected,
      child: ShadButton.ghost(
        mainAxisAlignment: MainAxisAlignment.start,
        enabled: inventory?.pending == false && available && (!selected || toggle),
        onPressed: activate,
        leading: SizedBox(width: 18, child: selected ? const Icon(LucideIcons.check, size: 16) : null),
        child: Text(label),
      ),
    );
    return [
      if (_screens.length > 1)
        ShadSelect<int>(
          key: ValueKey(target.id),
          initialValue: target.id,
          selectedOptionBuilder: (_, id) => Text(_screenLabel(widget.displays!.byId(id)!)),
          options: [for (final screen in _screens)
            ShadOption(value: screen.id, child: Text(_screenLabel(screen)))],
          onChanged: _chooseScreen,
        )
      else
        Text(_screenLabel(target)),
      const SizedBox(height: 8),
      if (inventory == null)
        Text(data?['ok'] == true ? '被控端分辨率列表不可用' : _message(data?['error']))
      else ...[
        if (widget.scale)
          Text(scale == null ? '被控端未提供显示缩放' : '当前缩放：$scale%')
        else
          Text('当前分辨率：${current!.width} × ${current.height}'),
        if (inventory.pending) Semantics(liveRegion: true, child: const Text('等待被控端确认…')),
        if (inventory.followError.isNotEmpty && !widget.scale)
          Text(_message(inventory.followError))
        else if (inventory.failed && inventory.failedRestore && !widget.scale)
          const Text('被控端未能恢复原分辨率')
        else if (inventory.failed && !inventory.failedRestore && inventory.failedScale == widget.scale)
          Text(widget.scale ? '被控端未能切换到请求的显示缩放' : '被控端未能切换到请求的分辨率'),
        if (widget.scale) ...[
          if (scale != null && inventory.scales.length < 2) const Text('该显示屏的缩放不可调整'),
          if (inventory.scales.length > 1)
            for (final percent in inventory.scales)
              choice('$percent%', percent == scale,
                  () => _applyDisplayChoice(inventory, target, scale: percent)),
        ] else ...[
          if (inventory.canFollow != null)
            choice('跟随当前显示屏', inventory.following,
                () => _applyFollowChoice(inventory, target),
                available: inventory.canFollow == true || inventory.following, toggle: true),
          if (inventory.following)
            if (inventory.followLocalSize case final local?)
              Text('跟随尺寸：${local.width} × ${local.height}'),
          if (inventory.canRestore != null)
            choice('跟随被控端', inventory.followingHost,
                () => _applyFollowChoice(inventory, target, host: true),
                available: inventory.canRestore == true),
          if (inventory.modes.isEmpty) const Text('被控端未提供可选分辨率'),
          for (final mode in inventory.modes)
            choice('${mode.width} × ${mode.height}', mode == current,
                () => _applyDisplayChoice(inventory, target, mode: mode),
                toggle: inventory.following),
        ],
      ],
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
      title: Text(!widget.displayModes ? '端口映射' : widget.scale ? '主机显示缩放' : '显示分辨率'),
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
                Text(_message(data?['error'])),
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

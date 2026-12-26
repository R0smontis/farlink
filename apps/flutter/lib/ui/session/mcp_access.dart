import 'dart:async';

import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/mcp/agent_session.dart';
import '../../core/mcp/pairing.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';

/// Only displayed in an existing desktop control window. No automatic grants.
class McpAccess extends StatefulWidget {
  const McpAccess({
    super.key,
    required this.controller,
    required this.identity,
    required this.onDialog,
    required this.canPrompt,
    this.panelKey,
  });
  final FarlinkController controller;
  final Object identity;
  final ValueChanged<bool> onDialog;
  final bool Function() canPrompt;
  final GlobalKey? panelKey;

  @override
  State<McpAccess> createState() => McpAccessState();
}

class McpAccessState extends State<McpAccess> {
  late final AgentSession agent;
  final _dismissed = <String, DateTime>{};
  List<PairingRequest> _requests = const [];
  Timer? _poll;
  bool _scanning = false;
  bool _dialog = false;
  ModalRoute<dynamic>? _commandRoute;

  @override
  void initState() {
    super.initState();
    final ctrl = widget.controller;
    agent = AgentSession(
      target: ctrl.agentTarget,
      capture: FarlinkNativeBridge.captureRemoteFrame,
      mouse: (flag, x, y, wheel) =>
          ctrl.sendMouse(actionFlag: flag, normX: x, normY: y, wheelY: wheel),
      key: (vk, down) => ctrl.sendKey(keyCode: vk, isDown: down),
      typeText: ctrl.sendAgentText,
      releaseInput: () {
        if (ctrl.mounted) ctrl.releaseSessionInput();
      },
      confirmTerminal: _confirmTerminal,
    )..addListener(_changed);
    _poll = Timer.periodic(
      const Duration(milliseconds: 1250),
      (_) => unawaited(_scan()),
    );
    unawaited(_scan());
  }

  @override
  void didUpdateWidget(McpAccess oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (widget.identity != oldWidget.identity) agent.revoke();
  }

  void pause() => agent.pause();

  void _changed() {
    if (!mounted) return;
    if (!agent.paired || agent.paused) _dismissCommand();
    if (agent.paired || agent.pending) _requests = const [];
    setState(() {});
  }

  void _dismissCommand() {
    final route = _commandRoute;
    _commandRoute = null;
    if (route == null) return;
    scheduleMicrotask(() {
      if (route.isActive) route.navigator?.removeRoute(route);
    });
  }

  @override
  void dispose() {
    _poll?.cancel();
    _dismissCommand();
    agent.removeListener(_changed);
    agent.dispose();
    super.dispose();
  }

  Future<void> _scan() async {
    if (_scanning || agent.pending || agent.paired || _dialog) return;
    _scanning = true;
    try {
      _dismissed.removeWhere((_, until) => !DateTime.now().isBefore(until));
      final next = (await PairingRequest.pending())
          .where((r) => !_dismissed.containsKey(r.id))
          .toList();
      if (!mounted || agent.pending || agent.paired || _dialog) return;
      if (next.length == _requests.length &&
          next.indexed.every((e) => e.$2.id == _requests[e.$1].id)) {
        return;
      }
      setState(() => _requests = next);
    } finally {
      _scanning = false;
    }
  }

  Future<void> _review(PairingRequest request) async {
    if (_dialog || !widget.canPrompt()) return;
    final ctrl = widget.controller;
    final session = ctrl.agentTarget();
    if (session == null) {
      ctrl.emitToast('请等待加密连接就绪并收到远端画面，再尝试授权', isError: true);
      return;
    }
    _dialog = true;
    widget.onDialog(true);
    try {
      final choices = AgentPermission.values
          .where(
            (mode) =>
                mode.index <= request.mode.index &&
                switch (mode) {
                  AgentPermission.view => true,
                  AgentPermission.control => session.mouse || session.keyboard,
                  AgentPermission.terminal => session.keyboard,
                },
          )
          .toList();
      var chosen = choices.last;
      var minutes = 15;
      final permitted = await showShadDialog<bool>(
        context: context,
        builder: (dialog) => StatefulBuilder(
          builder: (context, update) {
            final t = FarlinkTokens.of(context);
            Widget option(String label, bool active, VoidCallback select) =>
                active
                ? ShadButton(
                    size: ShadButtonSize.sm,
                    onPressed: select,
                    child: Text(label),
                  )
                : ShadButton.outline(
                    size: ShadButtonSize.sm,
                    onPressed: select,
                    child: Text(label),
                  );
            return ShadDialog(
              title: const Text('允许 AI 访问当前远控窗口？'),
              description: Text('请在 ${request.client} 中核对配对码，确认设备和权限。'),
              actions: [
                ShadButton.outline(
                  onPressed: () => Navigator.pop(dialog, false),
                  child: const Text('拒绝'),
                ),
                ShadButton(
                  onPressed: () => Navigator.pop(dialog, true),
                  child: const Text('仅允许本次'),
                ),
              ],
              child: SingleChildScrollView(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Container(
                      padding: const EdgeInsets.all(12),
                      decoration: BoxDecoration(
                        color: t.softButtonBg,
                        borderRadius: farlinkPanelRadius,
                      ),
                      child: Row(
                        children: [
                          Expanded(
                            child: Text(
                              session.name,
                              maxLines: 2,
                              overflow: TextOverflow.ellipsis,
                            ),
                          ),
                          const SizedBox(width: 12),
                          Text(
                            request.code,
                            style: TextStyle(
                              fontWeight: FontWeight.w600,
                              fontSize: 22,
                              letterSpacing: 3,
                              color: t.brandBlue,
                            ),
                          ),
                        ],
                      ),
                    ),
                    const SizedBox(height: 14),
                    Wrap(
                      spacing: 6,
                      runSpacing: 6,
                      children: [
                        for (final mode in choices)
                          option(
                            mode.label,
                            mode == chosen,
                            () => update(() => chosen = mode),
                          ),
                      ],
                    ),
                    const SizedBox(height: 10),
                    Text(switch (chosen) {
                      AgentPermission.view =>
                        '仅分享这台设备的远端画面。画面可能包含私人信息，并可能由 AI 服务处理。',
                      AgentPermission.control =>
                        '允许 AI 查看画面、操作鼠标和键盘。键盘可向任意窗口输入，包括终端。请只授权可信的助手。',
                      AgentPermission.terminal =>
                        '允许 AI 查看画面和操作鼠标键盘。终端工具的每条命令都需单独确认。普通键盘操作同样能输入命令。',
                    }, style: TextStyle(color: t.textSecondary, fontSize: 13)),
                    const SizedBox(height: 14),
                    Wrap(
                      spacing: 6,
                      children: [
                        for (final m in [5, 15, 30])
                          option(
                            '$m 分钟',
                            minutes == m,
                            () => update(() => minutes = m),
                          ),
                      ],
                    ),
                    const SizedBox(height: 9),
                    Text(
                      '本机接管输入会暂停。断开、切换设备或到期自动撤销。',
                      style: TextStyle(color: t.textSecondary, fontSize: 12),
                    ),
                  ],
                ),
              ),
            );
          },
        ),
      );
      if (!mounted) return;
      if (permitted == false) {
        setState(() {
          _dismissed[request.id] = request.expires;
          _requests.removeWhere((r) => r.id == request.id);
        });
      }
      if (permitted == true) {
        final ok = await agent.pair(
          request,
          session.binding,
          chosen,
          Duration(minutes: minutes),
        );
        if (!ok && mounted) ctrl.emitToast('配对已过期或会话已变化，请重新申请', isError: true);
      }
    } finally {
      if (mounted) {
        _dialog = false;
        widget.onDialog(false);
      }
    }
  }

  Future<bool> _confirmTerminal(String command) async {
    if (!mounted || _dialog || !widget.canPrompt()) return false;
    _dialog = true;
    widget.onDialog(true);
    final timer = Timer(const Duration(seconds: 50), _dismissCommand);
    try {
      return await showShadDialog<bool>(
            context: context,
            builder: (dialog) {
              _commandRoute = ModalRoute.of(dialog);
              return ShadDialog.alert(
                title: const Text('发送到远端终端？'),
                description: const Text('请确认远端光标位于正确的终端中。允许后将输入以下内容并按回车。'),
                actions: [
                  ShadButton.outline(
                    onPressed: () => Navigator.pop(dialog, false),
                    child: const Text('拒绝'),
                  ),
                  ShadButton(
                    onPressed: () => Navigator.pop(dialog, true),
                    child: const Text('发送这一条'),
                  ),
                ],
                child: ConstrainedBox(
                  constraints: const BoxConstraints(maxHeight: 170),
                  child: SingleChildScrollView(
                    child: Text(
                      command,
                      textDirection: TextDirection.ltr,
                      style: const TextStyle(
                        fontFamily: 'monospace',
                        fontSize: 14,
                      ),
                    ),
                  ),
                ),
              );
            },
          ) ==
          true;
    } finally {
      _commandRoute = null;
      timer.cancel();
      if (mounted) {
        _dialog = false;
        widget.onDialog(false);
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    if (!agent.paired && !agent.pending && _requests.isEmpty) {
      return const SizedBox.shrink();
    }
    final t = FarlinkTokens.of(context);
    final expiry = agent.deadline;
    final until = expiry == null
        ? ''
        : '${expiry.hour.toString().padLeft(2, '0')}:${expiry.minute.toString().padLeft(2, '0')}';
    Widget action(String text, VoidCallback fn, {bool primary = false}) =>
        GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: fn,
          child: Padding(
            padding: const EdgeInsets.symmetric(vertical: 7, horizontal: 9),
            child: Text(
              text,
              style: TextStyle(
                color: primary ? t.brandBlue : t.textPrimary,
                fontSize: 13,
                fontWeight: FontWeight.w600,
              ),
            ),
          ),
        );
    return DecoratedBox(
      key: widget.panelKey,
      decoration: BoxDecoration(
        color: t.cardBg,
        borderRadius: farlinkPanelRadius,
        border: Border.all(color: t.separator),
        boxShadow: const [
          BoxShadow(
            color: Color(0x30000000),
            blurRadius: 14,
            offset: Offset(0, 2),
          ),
        ],
      ),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 5, vertical: 1),
        child: Wrap(
          alignment: WrapAlignment.center,
          crossAxisAlignment: WrapCrossAlignment.center,
          children: [
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 6),
              child: Icon(LucideIcons.bot, size: 17, color: t.brandBlue),
            ),
            if (agent.paired) ...[
              ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 280),
                child: Text(
                  '${agent.paused ? 'MCP 已暂停' : 'MCP · ${agent.mode.label}'} · $until 到期',
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(color: t.textPrimary, fontSize: 13),
                ),
              ),
              action(
                agent.paused ? '继续' : '暂停',
                agent.paused ? agent.resume : agent.pause,
                primary: true,
              ),
              action('撤销', agent.revoke),
            ] else if (agent.pending)
              const Padding(padding: EdgeInsets.all(6), child: Text('MCP 正在配对'))
            else
              for (final request in _requests.take(3))
                action(
                  'MCP · ${request.code}  审核',
                  () => _review(request),
                  primary: true,
                ),
          ],
        ),
      ),
    );
  }
}

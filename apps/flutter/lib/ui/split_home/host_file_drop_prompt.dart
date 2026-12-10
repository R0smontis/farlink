import 'dart:async';

import 'package:flutter/foundation.dart' show setEquals;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/incoming_session.dart';
import '../../core/local_preferences.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';

class HostFileDropPrompt extends ConsumerStatefulWidget {
  const HostFileDropPrompt({super.key, required this.child});
  final Widget child;

  @override
  ConsumerState<HostFileDropPrompt> createState() => _HostFileDropPromptState();
}

class _HostFileDropPromptState extends ConsumerState<HostFileDropPrompt> {
  late final _controller = ref.read(farlinkControllerProvider.notifier);
  Set<(String, int)> _targets = const {};
  int _token = 0;
  int? _handled;

  void _bind(Set<(String, int)> targets) {
    if (setEquals(_targets, targets)) return;
    _targets = targets;
    final previous = _token;
    _handled = null;
    _token = targets.isEmpty ? 0 : FarlinkNativeBridge.allocateShellToken();
    if (_token == 0) {
      unawaited(_controller.hostDropWindow('clear', previous));
      return;
    }
    final token = _token;
    WidgetsBinding.instance.addPostFrameCallback((_) async {
      if (!mounted || _token != token) return;
      final bound = await _controller.hostDropWindow('host_drop_target', token);
      if (!bound && mounted && _token == token) {
        _controller.emitToast('当前窗口无法接收拖入的文件。', isError: true);
      }
    });
  }

  @override
  void dispose() {
    if (_token != 0) unawaited(_controller.hostDropWindow('clear', _token));
    super.dispose();
  }

  void _resolve(HostFileDropOffer offer, IncomingSession? target) {
    if (offer.token != _token || _handled == offer.id) return;
    setState(() => _handled = offer.id);
    if (target == null) {
      unawaited(_controller.hostDropWindow('dismiss_host_drop', offer.token, id: offer.id));
    } else {
      _controller.confirmHostDrop(target, offer);
    }
  }

  @override
  Widget build(BuildContext context) {
    final (enabled, incoming, offer) = ref.watch(farlinkControllerProvider.select((s) => (
      s.snapshot.coreLoaded && !s.mobileViewer && s.snapshot.local.preferences.dragDropPrompt == true,
      s.snapshot.incomingSessions, s.snapshot.local.preferences.hostFileDrop,
    )));
    final eligible = enabled && ModalRoute.isCurrentOf(context) == true
        ? incoming.where((s) => s.canSendFiles) : const <IncomingSession>[];
    _bind({for (final s in eligible) (s.remoteId, s.ticket)});
    if (offer == null || offer.token != _token || offer.id == _handled) return widget.child;
    final tokens = FarlinkTokens.of(context);
    return Stack(children: [
      Positioned.fill(child: widget.child),
      Positioned(top: 12, right: 12, bottom: 12, left: 12, child: Align(
        alignment: Alignment.topCenter,
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 460),
          child: DecoratedBox(
            decoration: BoxDecoration(color: tokens.cardBg, borderRadius: BorderRadius.circular(8),
                border: Border.all(color: tokens.border)),
            child: SingleChildScrollView(padding: const EdgeInsets.all(16), child: Column(
              mainAxisSize: MainAxisSize.min, crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(offer.count > 256 ? '一次最多发送 256 个文件' : '发送 ${offer.count} 个文件给主控端？',
                    style: TextStyle(fontWeight: FontWeight.w600, color: tokens.textPrimary)),
                if (offer.names.isNotEmpty) ...[
                  const SizedBox(height: 6),
                  Text(offer.names.join('、'), maxLines: 3, overflow: TextOverflow.ellipsis),
                ],
                const SizedBox(height: 10),
                Wrap(spacing: 8, runSpacing: 8, children: [
                  if (offer.count <= 256)
                    for (final s in eligible)
                      ShadButton(size: ShadButtonSize.sm, onPressed: () => _resolve(offer, s),
                        child: Text(s.displayName == s.remoteId ? '发送给 ${s.remoteId}' : '发送给 ${s.displayName} (${s.remoteId})',
                            overflow: TextOverflow.ellipsis)),
                  ShadButton.outline(size: ShadButtonSize.sm, onPressed: () => _resolve(offer, null), child: const Text('取消')),
                ]),
              ],
            )),
          ),
        ),
      )),
    ]);
  }
}

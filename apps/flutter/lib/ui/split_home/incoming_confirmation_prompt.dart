import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/incoming_session.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';

class IncomingConfirmationPrompt extends ConsumerStatefulWidget {
  const IncomingConfirmationPrompt({super.key, required this.child});

  final Widget child;

  @override
  ConsumerState<IncomingConfirmationPrompt> createState() =>
      _IncomingConfirmationPromptState();
}

class _IncomingConfirmationPromptState
    extends ConsumerState<IncomingConfirmationPrompt> {
  late final FarlinkController _controller =
      ref.read(farlinkControllerProvider.notifier);
  bool? _reportedUi;

  void _syncUi(bool active) {
    if (_reportedUi == active) return;
    _reportedUi = active;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted || _reportedUi != active) return;
      _controller.setIncomingConfirmationUi(active);
    });
  }

  @override
  void dispose() {
    if (_reportedUi == true) {
      _controller.setIncomingConfirmationUi(false, refresh: false);
    }
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final (active, requests) = ref.watch(
      farlinkControllerProvider.select((s) => (
        s.snapshot.coreLoaded && !s.mobileViewer && !s.appLocked,
        s.snapshot.incomingConfirmationRequests,
      )),
    );
    _syncUi(active);
    if (!active || requests.isEmpty) return widget.child;

    final tokens = FarlinkTokens.of(context);
    return Stack(
      children: [
        Positioned.fill(child: widget.child),
        Positioned(
          top: 12,
          right: 12,
          bottom: 12,
          left: 12,
          child: Align(
            alignment: Alignment.topCenter,
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 460),
              child: DecoratedBox(
                decoration: BoxDecoration(
                  color: tokens.cardBg,
                  borderRadius: farlinkPanelRadius,
                  border: Border.all(color: tokens.border),
                ),
                child: SingleChildScrollView(
                  padding: const EdgeInsets.all(16),
                  child: Column(
                    mainAxisSize: MainAxisSize.min,
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      for (int i = 0; i < requests.length; i++) ...[
                        if (i > 0) ...[
                          const SizedBox(height: 12),
                          Container(height: 1, color: tokens.border),
                          const SizedBox(height: 12),
                        ],
                        _ConfirmationCard(
                          request: requests[i],
                          tokens: tokens,
                          onAllow: () => _controller.decideIncomingRequest(
                            requests[i].remoteId,
                            requests[i].ticket,
                            allow: true,
                          ),
                          onDeny: () => _controller.decideIncomingRequest(
                            requests[i].remoteId,
                            requests[i].ticket,
                            allow: false,
                          ),
                        ),
                      ],
                    ],
                  ),
                ),
              ),
            ),
          ),
        ),
      ],
    );
  }
}

class _ConfirmationCard extends StatelessWidget {
  const _ConfirmationCard({
    required this.request,
    required this.tokens,
    required this.onAllow,
    required this.onDeny,
  });

  final IncomingConfirmationRequest request;
  final FarlinkTokens tokens;
  final VoidCallback onAllow;
  final VoidCallback onDeny;

  @override
  Widget build(BuildContext context) {
    final identity = request.displayName == request.remoteId
        ? request.remoteId
        : '${request.displayName} (${request.remoteId})';
    final channel = request.lan ? '局域网直连' : '远程协助';
    final countdown = request.remainingSeconds > 0
        ? ' · 剩余 ${request.remainingSeconds} 秒'
        : '';

    return Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Row(
          children: [
            HomeIcon(HomeGlyph.security, size: 18, color: tokens.textPrimary),
            const SizedBox(width: 8),
            Expanded(
              child: Text(
                '是否允许 $identity 接入控制？',
                style: TextStyle(
                  fontSize: 14,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
            ),
          ],
        ),
        const SizedBox(height: 6),
        Text(
          '$channel请求接入本机桌面$countdown',
          style: TextStyle(fontSize: 12, color: tokens.textMuted),
        ),
        const SizedBox(height: 12),
        Row(
          mainAxisAlignment: MainAxisAlignment.end,
          children: [
            ShadButton.outline(
              size: ShadButtonSize.sm,
              onPressed: onDeny,
              child: const Text('拒绝'),
            ),
            const SizedBox(width: 8),
            ShadButton(
              size: ShadButtonSize.sm,
              onPressed: onAllow,
              child: const Text('允许'),
            ),
          ],
        ),
      ],
    );
  }
}

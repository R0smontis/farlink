import 'dart:async';

import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';

/// The native traffic lights overlay the left edge of the Flutter view.
/// Only the title and its unused space drag/zoom the window, never the tools.
class MacTransferWindow extends StatelessWidget {
  const MacTransferWindow({
    super.key,
    required this.peerName,
    required this.child,
    this.tools,
  });

  final String peerName;
  final Widget child;
  final Widget? tools;

  static const inlineWidth = 732.0;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final title = peerName.isEmpty ? '文件传输' : '文件传输 · $peerName';
    return ColoredBox(
      color: dark ? tokens.sidebarBg : const Color(0xFFEDEDED),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          LayoutBuilder(
            builder: (context, bounds) => Row(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Expanded(
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onPanStart: (_) => unawaited(
                      FarlinkNativeBridge.fileTransferTitleGesture(),
                    ),
                    onDoubleTap: () => unawaited(
                      FarlinkNativeBridge.fileTransferTitleGesture(zoom: true),
                    ),
                    child: Container(
                      height: 52,
                      padding: const EdgeInsets.only(left: 84, right: 12),
                      alignment: Alignment.centerLeft,
                      child: Text(
                        title,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          color: tokens.textSecondary,
                          fontSize: 13,
                          fontWeight: FontWeight.w600,
                        ),
                      ),
                    ),
                  ),
                ),
                if (tools != null)
                  Padding(
                    padding: const EdgeInsets.fromLTRB(0, 12, 16, 12),
                    child: ConstrainedBox(
                      constraints: BoxConstraints(
                        maxWidth: bounds.maxWidth - 200,
                      ),
                      child: tools,
                    ),
                  ),
              ],
            ),
          ),
          Expanded(child: child),
        ],
      ),
    );
  }
}

import 'dart:async';

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/widgets.dart';

import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/windows_fluent.dart';

/// This is a secondary Flutter view. Window-manager's global caption actions
/// target the home window, so always address the specific transfer view.
class WindowsTransferWindow extends StatefulWidget {
  const WindowsTransferWindow({
    super.key,
    required this.peerName,
    required this.child,
    this.tools,
  });

  final String peerName;
  final Widget child;
  final Widget? tools;

  @override
  State<WindowsTransferWindow> createState() => _WindowsTransferWindowState();
}

class _WindowsTransferWindowState extends State<WindowsTransferWindow>
    with WidgetsBindingObserver {
  bool _maximized = false;
  int? _viewId;
  bool _scheduled = false;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
  }

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    final id = View.of(context).viewId;
    if (_viewId == id) return;
    _viewId = id;
    didChangeMetrics();
  }

  @override
  void didChangeMetrics() {
    if (_scheduled) return;
    _scheduled = true;
    WidgetsBinding.instance.addPostFrameCallback((_) async {
      _scheduled = false;
      if (!mounted) return;
      final id = _viewId!;
      final max = await FarlinkNativeBridge.fileTransferWindowAction(
        id,
        'maximized',
      );
      if (mounted && id == _viewId && max != null && max != _maximized) {
        setState(() => _maximized = max);
      }
    });
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    super.dispose();
  }

  void _action(String name) {
    unawaited(FarlinkNativeBridge.fileTransferWindowAction(_viewId!, name));
  }

  Widget _caption(String command, String label, IconData glyph) =>
      fluent.HoverButton(
        key: ValueKey('ft-window-$command'),
        semanticLabel: label,
        onPressed: () => _action(command),
        builder: (context, states) {
          final theme = fluent.FluentTheme.of(context);
          final red =
              command == 'close' &&
              (states.contains(WidgetState.hovered) ||
                  states.contains(WidgetState.pressed));
          return Container(
            width: 46,
            height: 36,
            alignment: Alignment.center,
            color: red
                ? const Color(0xFFC42B1C)
                : fluent.ButtonThemeData.uncheckedInputColor(
                    theme,
                    states,
                    transparentWhenNone: true,
                  ),
            child: Icon(
              glyph,
              size: 11,
              color: red ? const Color(0xFFFFFFFF) : null,
            ),
          );
        },
      );

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final title = widget.peerName.isEmpty
        ? '文件传输'
        : '文件传输 · ${widget.peerName}';
    // Sibling hit regions keep a double click in the toolbar from maximizing
    // this window. The narrow version moves the tools to the browser.
    return WindowsFluent(
      child: fluent.NavigationView(
        titleBar: Stack(
          children: [
            fluent.TitleBar(
              isBackButtonVisible: false,
              height: 48,
              onDragStarted: () => _action('drag'),
              onDoubleTap: () => _action('zoom'),
            ),
            Positioned.fill(
              child: Row(
                children: [
                  const SizedBox(width: 16),
                  Expanded(
                    child: IgnorePointer(
                      child: Text(
                        title,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          color: tokens.textPrimary,
                          fontSize: 13,
                          fontWeight: FontWeight.w600,
                        ),
                      ),
                    ),
                  ),
                  if (widget.tools != null) ...[
                    const SizedBox(width: 12),
                    widget.tools!,
                    const SizedBox(width: 16),
                  ],
                  Align(
                    alignment: Alignment.topRight,
                    child: _caption(
                      'minimize',
                      '最小化',
                      fluent.WindowsIcons.chrome_minimize,
                    ),
                  ),
                  Align(
                    alignment: Alignment.topRight,
                    child: _caption(
                      'zoom',
                      _maximized ? '还原窗口' : '最大化',
                      _maximized
                          ? fluent.WindowsIcons.chrome_restore
                          : fluent.WindowsIcons.chrome_maximize,
                    ),
                  ),
                  Align(
                    alignment: Alignment.topRight,
                    child: _caption(
                      'close',
                      '关闭文件传输窗口',
                      fluent.WindowsIcons.chrome_close,
                    ),
                  ),
                ],
              ),
            ),
          ],
        ),
        content: widget.child,
      ),
    );
  }
}

Widget windowsTransferButton({
  Key? key,
  required VoidCallback? onPressed,
  required Widget child,
  EdgeInsets? padding,
  double? height,
}) => SizedBox(
  height: height,
  child: fluent.Button(
    key: key,
    style: fluent.ButtonStyle(padding: WidgetStatePropertyAll(padding)),
    onPressed: onPressed,
    child: child,
  ),
);

class WindowsViewButton extends StatelessWidget {
  const WindowsViewButton({
    super.key,
    required this.selected,
    required this.label,
    required this.icon,
    required this.onPressed,
  });
  final bool selected;
  final String label;
  final IconData icon;
  final VoidCallback onPressed;

  @override
  Widget build(BuildContext context) {
    final t = FarlinkTokens.of(context);
    final color = selected ? t.keycapText : t.textSecondary;
    return Semantics(
      selected: selected,
      child: fluent.HoverButton(
        onPressed: onPressed,
        builder: (context, states) => Container(
          height: 24,
          padding: const EdgeInsets.symmetric(horizontal: 8),
          decoration: BoxDecoration(
            color: selected
                ? t.keycapBg
                : states.contains(WidgetState.hovered)
                ? t.sidebarHoverBg
                : null,
            border: states.contains(WidgetState.focused)
                ? Border.all(color: t.brandBlue, width: 0)
                : null,
            borderRadius: farlinkFieldRadius,
          ),
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              Icon(icon, size: 14, color: color),
              const SizedBox(width: 4),
              Text(label, style: TextStyle(fontSize: 12, color: color)),
            ],
          ),
        ),
      ),
    );
  }
}

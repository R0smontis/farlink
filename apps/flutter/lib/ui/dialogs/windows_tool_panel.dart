import 'package:flutter/foundation.dart' show listEquals;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';
import '../split_home/device_tools.dart';
import '../split_home/windows_home_layout.dart';
import '../widgets/home_icon.dart';

class WindowsToolPanel extends StatefulWidget {
  const WindowsToolPanel({
    super.key,
    required this.order,
    required this.actions,
    required this.onSave,
  });

  final List<DeviceTool> order;
  final Map<DeviceTool, VoidCallback?> actions;
  final ValueChanged<List<DeviceTool>>? onSave;

  @override
  State<WindowsToolPanel> createState() => _WindowsToolPanelState();
}

class _WindowsToolPanelState extends State<WindowsToolPanel> {
  late List<DeviceTool> _order = widget.order;
  List<DeviceTool>? _draft;

  void _move(int from, int to) {
    final draft = _draft;
    if (draft == null || from == to) return;
    setState(() => draft.insert(to, draft.removeAt(from)));
  }

  void _save() {
    final order = List<DeviceTool>.unmodifiable(_draft!);
    setState(() {
      _order = order;
      _draft = null;
    });
    widget.onSave!(order);
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final tools = _draft ?? _order;
    final editing = _draft != null;
    final changed = !listEquals(_order, tools);
    return ShadDialog(
      constraints: const BoxConstraints(maxWidth: 496, maxHeight: 600),
      padding: EdgeInsets.zero,
      scrollable: false,
      radius: farlinkDialogRadius,
      removeBorderRadiusWhenTiny: false,
      border: const Border(),
      backgroundColor: tokens.workspaceBg,
      closeIcon: const SizedBox.shrink(),
      child: Column(
        children: [
          SizedBox(
            height: 72,
            child: Padding(
              padding: const EdgeInsets.symmetric(horizontal: 24),
              child: Row(
                children: [
                  Expanded(
                    child: Text(
                      '更多工具',
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(
                        fontSize: 18,
                        fontWeight: FontWeight.w600,
                        color: tokens.textPrimary,
                      ),
                    ),
                  ),
                  if (editing)
                    Flexible(
                      flex: 2,
                      child: Text(
                        '前 ${DeviceTool.visible} 项显示在设备首页',
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: 12,
                          color: tokens.textSecondary,
                        ),
                      ),
                    ),
                  if (!editing && widget.onSave != null)
                    SizedBox(
                      width: 80,
                      height: 28,
                      child: ShadButton.outline(
                        padding: EdgeInsets.zero,
                        onPressed: () => setState(() => _draft = [..._order]),
                        child: const Text(
                          '调整顺序',
                          style: TextStyle(fontSize: 13),
                        ),
                      ),
                    ),
                ],
              ),
            ),
          ),
          Expanded(
            child: ReorderableList(
              padding: const EdgeInsets.symmetric(horizontal: 24, vertical: 16),
              itemCount: tools.length,
              onReorderItem: _move,
              itemBuilder: (context, index) {
                final tool = tools[index];
                return Padding(
                  key: ValueKey(tool),
                  padding: EdgeInsets.only(
                    bottom: index == tools.length - 1 ? 0 : WindowsHome.rowGap,
                  ),
                  child: _ToolRow(
                    tool: tool,
                    index: index,
                    editing: editing,
                    action: widget.actions[tool],
                  ),
                );
              },
            ),
          ),
          Padding(
            padding: const EdgeInsets.all(24),
            child: SizedBox(
              height: 32,
              child: Row(
                mainAxisAlignment: MainAxisAlignment.end,
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  if (editing) ...[
                    Expanded(
                      child: ShadButton(
                        padding: EdgeInsets.zero,
                        enabled: changed,
                        onPressed: changed ? _save : null,
                        child: const Text('保存'),
                      ),
                    ),
                    const SizedBox(width: 8),
                  ],
                  Flexible(
                    child: SizedBox(
                      width: 220,
                      child: ShadButton.outline(
                        padding: EdgeInsets.zero,
                        onPressed: editing
                            ? () => setState(() => _draft = null)
                            : () => Navigator.of(context).pop(),
                        child: Text(editing ? '取消' : '关闭'),
                      ),
                    ),
                  ),
                ],
              ),
            ),
          ),
        ],
      ),
    );
  }
}

class _ToolRow extends StatelessWidget {
  const _ToolRow({
    required this.tool,
    required this.index,
    required this.editing,
    required this.action,
  });

  final DeviceTool tool;
  final int index;
  final bool editing;
  final VoidCallback? action;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final foreground = action == null ? tokens.textMuted : tokens.textPrimary;
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final background = index < DeviceTool.visible
        ? (dark ? tokens.cardBg : tokens.sidebarBg)
        : tokens.workspaceBg;
    final height = MediaQuery.sizeOf(context).width < 400 ? 48.0 : 56.0;
    final content = Padding(
      padding: const EdgeInsets.symmetric(horizontal: 20),
      child: Row(
        children: [
          if (editing)
            ReorderableDragStartListener(
              index: index,
              child: MouseRegion(
                cursor: SystemMouseCursors.grab,
                child: SizedBox(
                  width: 44,
                  height: height,
                  child: Align(
                    alignment: Alignment.centerLeft,
                    child: Icon(
                      LucideIcons.gripVertical,
                      size: 18,
                      color: tokens.textSecondary,
                      semanticLabel: '拖动排序${tool.label}',
                    ),
                  ),
                ),
              ),
            ),
          HomeIcon(tool.listIcon ?? tool.icon, size: 22, color: foreground),
          const SizedBox(width: 18),
          Expanded(
            child: Text(
              tool.label,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              textAlign: TextAlign.start,
              style: TextStyle(
                fontSize: 14,
                fontWeight: FontWeight.w400,
                color: foreground,
              ),
            ),
          ),
          if (!editing)
            HomeIcon(HomeGlyph.right, size: 14, color: tokens.textMuted),
        ],
      ),
    );
    if (editing || action == null) {
      return Container(
        height: height,
        decoration: BoxDecoration(
          color: background,
          borderRadius: WindowsHome.cardRadius,
        ),
        child: content,
      );
    }
    return ShadButton.ghost(
      height: height,
      padding: EdgeInsets.zero,
      expands: true,
      backgroundColor: background,
      hoverBackgroundColor: tokens.softButtonHoverBg,
      onPressed: () {
        Navigator.of(context).pop();
        action!();
      },
      child: content,
    );
  }
}

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

class MacDeviceInfoDialog extends StatelessWidget {
  const MacDeviceInfoDialog({
    super.key,
    required this.name,
    required this.hardware,
    required this.connection,
    this.onRename,
    this.onDelete,
  });

  static bool get enabled => defaultTargetPlatform == TargetPlatform.macOS;

  final String name;
  final List<(String, String)> hardware;
  final List<(String, String)> connection;
  final VoidCallback? onRename;
  final VoidCallback? onDelete;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final line = dark ? tokens.separator : const Color(0xFFECECEC);
    Widget button(String label, VoidCallback? next, {bool primary = false}) {
      final fill = primary ? tokens.brandBlue : tokens.softButtonBg;
      final color = primary ? tokens.onBrand : tokens.textPrimary;
      return ShadButton(
        height: 0,
        padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
        backgroundColor: fill,
        hoverBackgroundColor: primary
            ? fill.withValues(alpha: .85)
            : tokens.softButtonHoverBg,
        foregroundColor: color,
        hoverForegroundColor: color,
        onPressed: () {
          Navigator.of(context).pop();
          next?.call();
        },
        child: ConstrainedBox(
          constraints: const BoxConstraints(minWidth: 52),
          child: Text(
            label,
            textAlign: TextAlign.center,
            style: const TextStyle(fontSize: 13, height: 1.25),
          ),
        ),
      );
    }

    Widget group(List<(String, String)> rows, {Widget? action}) => Container(
      padding: const EdgeInsets.symmetric(horizontal: 10),
      decoration: BoxDecoration(
        color: dark ? tokens.cardBg : const Color(0xFFF9F9F9),
        borderRadius: BorderRadius.circular(6),
        border: Border.all(color: line, width: .5),
      ),
      child: Column(
        children: [
          for (final (index, (label, value)) in rows.indexed) ...[
            if (index > 0) Container(height: .5, color: line),
            Padding(
              padding: const EdgeInsets.symmetric(vertical: 6.5),
              child: Row(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  SizedBox(
                    width: 94,
                    child: Text(
                      label,
                      style: TextStyle(
                        fontSize: 13,
                        height: 1.36,
                        color: tokens.textPrimary,
                      ),
                    ),
                  ),
                  Expanded(
                    child: Text(
                      value,
                      textAlign: TextAlign.end,
                      style: TextStyle(
                        fontSize: 13,
                        height: 1.36,
                        color: tokens.textSecondary,
                      ),
                    ),
                  ),
                ],
              ),
            ),
          ],
          if (action != null) ...[
            Container(height: .5, color: line),
            Padding(
              padding: const EdgeInsets.symmetric(vertical: 6),
              child: Align(alignment: Alignment.centerRight, child: action),
            ),
          ],
        ],
      ),
    );

    return Semantics(
      namesRoute: true,
      label: '设备详情',
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: ShadDialog(
          constraints: const BoxConstraints(maxWidth: 640, maxHeight: 460),
          scrollable: false,
          padding: EdgeInsets.zero,
          border: const Border(),
          backgroundColor: tokens.workspaceBg,
          radius: BorderRadius.circular(16),
          removeBorderRadiusWhenTiny: false,
          closeIcon: const SizedBox.shrink(),
          child: Column(
            children: [
              Expanded(
                child: SingleChildScrollView(
                  padding: const EdgeInsets.all(20),
                  child: Column(
                    spacing: 10,
                    children: [
                      group(
                        [('名称', name)],
                        action: onRename == null
                            ? null
                            : button('修改备注', onRename),
                      ),
                      if (hardware.isNotEmpty) group(hardware),
                      group(connection),
                    ],
                  ),
                ),
              ),
              Container(height: .5, color: line),
              Padding(
                padding: const EdgeInsets.symmetric(
                  horizontal: 20,
                  vertical: 17,
                ),
                child: Row(
                  children: [
                    if (onDelete != null) button('删除设备', onDelete),
                    const Spacer(),
                    button('完成', null, primary: true),
                  ],
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

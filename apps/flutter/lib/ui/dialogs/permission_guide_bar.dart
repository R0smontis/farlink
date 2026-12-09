import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';

/// ⑨ 引导体系 (`AppPermissionFloatingBarPanel` in 05-界面结构.md):
/// Domain-specific macOS permission bar; renders nothing when all permissions
/// are granted.
class PermissionGuideBar extends StatelessWidget {
  const PermissionGuideBar({
    super.key,
    required this.permissions,
    required this.onOpenScreenRecording,
    required this.onOpenAccessibility,
  });

  final PermissionState permissions;
  final VoidCallback onOpenScreenRecording;
  final VoidCallback onOpenAccessibility;

  @override
  Widget build(BuildContext context) {
    if (!permissions.requiresGuide) return const SizedBox.shrink();
    final tokens = FarlinkTokens.of(context);

    return Container(
      margin: const EdgeInsets.fromLTRB(18, 12, 18, 0),
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
      decoration: BoxDecoration(
        color: tokens.sidebarBg,
        borderRadius: BorderRadius.circular(9),
        border: Border.all(color: tokens.warning.withValues(alpha: 0.45)),
      ),
      child: Row(
        children: [
          Icon(LucideIcons.shieldAlert, size: 16, color: tokens.warning),
          const SizedBox(width: 10),
          Expanded(
            child: Text(
              '被控需授予系统权限',
              style: TextStyle(
                fontSize: 12.5,
                fontWeight: FontWeight.w500,
                color: tokens.textPrimary,
              ),
            ),
          ),
          if (!permissions.screenRecording)
            Padding(
              padding: const EdgeInsets.only(right: 6),
              child: ShadButton.outline(
                size: ShadButtonSize.sm,
                height: 26,
                padding: const EdgeInsets.symmetric(horizontal: 10),
                onPressed: onOpenScreenRecording,
                child: const Text('授予屏幕录制', style: TextStyle(fontSize: 11.5)),
              ),
            ),
          if (!permissions.accessibility)
            ShadButton.outline(
              size: ShadButtonSize.sm,
              height: 26,
              padding: const EdgeInsets.symmetric(horizontal: 10),
              onPressed: onOpenAccessibility,
              child: const Text('授予辅助功能', style: TextStyle(fontSize: 11.5)),
            ),
        ],
      ),
    );
  }
}

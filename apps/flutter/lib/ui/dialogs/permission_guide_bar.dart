import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';

/// ⑨ 引导体系 (`AppPermissionFloatingBarPanel` in 05-界面结构.md):
/// Domain-specific macOS permission bar; renders nothing when all permissions
/// are granted.
class PermissionGuideBar extends StatelessWidget {
  const PermissionGuideBar({
    super.key,
    required this.permissions,
    required this.onOpenScreenRecording,
    required this.onOpenAccessibility,
    this.onDismiss,
  });

  final PermissionState permissions;
  final VoidCallback onOpenScreenRecording;
  final VoidCallback onOpenAccessibility;
  final VoidCallback? onDismiss;

  @override
  Widget build(BuildContext context) {
    if (!permissions.requiresGuide || permissions.allGranted) {
      return const SizedBox.shrink();
    }
    final tokens = FarlinkTokens.of(context);
    final compact = MediaQuery.sizeOf(context).width < 720;

    return Center(
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxWidth: 760),
        child: Container(
          margin: compact
              ? const EdgeInsets.fromLTRB(16, 10, 16, 0)
              : const EdgeInsets.fromLTRB(38, 12, 38, 0),
          padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 7),
          decoration: BoxDecoration(
            color: tokens.warning.withValues(alpha: 0.08),
            borderRadius: farlinkFieldRadius,
            border: Border.all(color: tokens.warning.withValues(alpha: 0.28)),
          ),
          child: Row(
            children: [
              const HomeIcon(HomeGlyph.warning, size: 15),
              const SizedBox(width: 8),
              Expanded(
                child: Text(
                  '被控需授予系统权限',
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 12,
                    fontWeight: FontWeight.w500,
                    color: tokens.textPrimary,
                  ),
                ),
              ),
              if (!permissions.screenRecording)
                Padding(
                  padding: const EdgeInsets.only(left: 8),
                  child: ShadButton.outline(
                    size: ShadButtonSize.sm,
                    height: 24,
                    padding: const EdgeInsets.symmetric(horizontal: 9),
                    onPressed: onOpenScreenRecording,
                    child: const Text('授予屏幕录制', style: TextStyle(fontSize: 11)),
                  ),
                ),
              if (!permissions.accessibility)
                Padding(
                  padding: const EdgeInsets.only(left: 6),
                  child: ShadButton.outline(
                    size: ShadButtonSize.sm,
                    height: 24,
                    padding: const EdgeInsets.symmetric(horizontal: 9),
                    onPressed: onOpenAccessibility,
                    child: const Text('授予辅助功能', style: TextStyle(fontSize: 11)),
                  ),
                ),
              if (onDismiss != null) ...[
                const SizedBox(width: 4),
                ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  width: 24,
                  height: 24,
                  padding: EdgeInsets.zero,
                  onPressed: onDismiss,
                  child: HomeIcon(
                    HomeGlyph.close,
                    size: 13.5,
                    color: tokens.textMuted,
                    semanticLabel: '关闭权限提示',
                  ),
                ),
              ],
            ],
          ),
        ),
      ),
    );
  }
}

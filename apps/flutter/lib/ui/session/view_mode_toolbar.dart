import 'package:flutter/foundation.dart' show ValueListenable;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

/// 观看模式专用精简工具栏 (`ViewModeToolbarView` in 05-界面结构.md §4):
/// Separates viewer actions (zoom, reset, small window, return to control)
/// from operator control center.
class ViewModeToolbar extends StatelessWidget {
  const ViewModeToolbar({
    super.key,
    required this.zoomPercent,
    required this.viewOnlyLocked,
    required this.smallWindowMode,
    required this.showSmallWindow,
    required this.annotating,
    required this.onToggleAnnotation,
    required this.onClearAnnotations,
    required this.onZoomOut,
    required this.onZoomReset,
    required this.onZoomIn,
    required this.onToggleSmallWindow,
    required this.onReturnToControl,
  });

  final ValueListenable<int> zoomPercent;
  final bool viewOnlyLocked;
  final bool smallWindowMode;
  final bool showSmallWindow;
  final bool annotating;
  final VoidCallback? onToggleAnnotation;
  final VoidCallback onClearAnnotations;
  final VoidCallback onZoomOut;
  final VoidCallback onZoomReset;
  final VoidCallback onZoomIn;
  final VoidCallback onToggleSmallWindow;
  final VoidCallback onReturnToControl;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      height: 38,
      padding: const EdgeInsets.symmetric(horizontal: 10),
      decoration: BoxDecoration(
        color: tokens.cardBg.withValues(alpha: 0.94),
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: tokens.border),
        boxShadow: const [
          BoxShadow(
            color: Color(0x28000000),
            blurRadius: 16,
            offset: Offset(0, 6),
          ),
        ],
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(LucideIcons.eye, size: 14, color: tokens.brandBlue),
          const SizedBox(width: 6),
          Text(
            '观看模式',
            style: TextStyle(
              fontSize: 12,
              fontWeight: FontWeight.w600,
              color: tokens.textPrimary,
            ),
          ),
          Container(
            width: 1,
            height: 16,
            margin: const EdgeInsets.symmetric(horizontal: 10),
            color: tokens.separator,
          ),
          if (onToggleAnnotation != null)
            ShadTooltip(
              builder: (_) => Text(annotating ? '结束批注' : '批注'),
              child: ShadButton.ghost(
                width: 28,
                height: 26,
                padding: EdgeInsets.zero,
                backgroundColor: annotating ? tokens.sidebarSelectedBg : null,
                onPressed: onToggleAnnotation,
                child: Semantics(
                  label: annotating ? '结束批注' : '批注',
                  child: const Icon(LucideIcons.pencil, size: 14),
                ),
              ),
            ),
          if (annotating)
            ShadTooltip(
              builder: (_) => const Text('清除批注'),
              child: ShadButton.ghost(
                width: 28,
                height: 26,
                padding: EdgeInsets.zero,
                onPressed: onClearAnnotations,
                child: Semantics(
                  label: '清除批注',
                  child: const Icon(LucideIcons.eraser, size: 14),
                ),
              ),
            ),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            width: 26,
            height: 26,
            padding: EdgeInsets.zero,
            onPressed: onZoomOut,
            child: Icon(
              LucideIcons.zoomOut,
              size: 14,
              color: tokens.textPrimary,
            ),
          ),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            height: 26,
            padding: const EdgeInsets.symmetric(horizontal: 6),
            onPressed: onZoomReset,
            child: ValueListenableBuilder<int>(
              valueListenable: zoomPercent,
              builder: (_, percent, _) => Text(
                '$percent%',
                style: TextStyle(
                  fontSize: 11.5,
                  fontFeatures: const [FontFeature.tabularFigures()],
                  color: tokens.textPrimary,
                ),
              ),
            ),
          ),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            width: 26,
            height: 26,
            padding: EdgeInsets.zero,
            onPressed: onZoomIn,
            child: Icon(
              LucideIcons.zoomIn,
              size: 14,
              color: tokens.textPrimary,
            ),
          ),
          const SizedBox(width: 4),
          if (showSmallWindow)
            ShadButton.ghost(
              size: ShadButtonSize.sm,
              width: 26,
              height: 26,
              padding: EdgeInsets.zero,
              onPressed: onToggleSmallWindow,
              child: Icon(
                smallWindowMode
                    ? LucideIcons.maximize2
                    : LucideIcons.pictureInPicture2,
                size: 14,
                color: tokens.textPrimary,
              ),
            ),
          if (!viewOnlyLocked) ...[
            const SizedBox(width: 8),
            ShadButton.secondary(
              size: ShadButtonSize.sm,
              height: 26,
              padding: const EdgeInsets.symmetric(horizontal: 10),
              onPressed: onReturnToControl,
              child: Text(
                '返回控制',
                style: TextStyle(fontSize: 11.5, color: tokens.textPrimary),
              ),
            ),
          ],
        ],
      ),
    );
  }
}

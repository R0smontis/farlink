import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';

/// ⑧ 四层提示第4层 (`ConnectErrorAlertView` in 05-界面结构.md):
/// Presents a structured cause checklist instead of a vague single-line error.
class ConnectErrorDialog extends StatelessWidget {
  const ConnectErrorDialog({
    super.key,
    required this.report,
    required this.onDismiss,
    this.onRetryPassword,
    this.onRetryDirect,
  });

  final ConnectErrorReport report;
  final VoidCallback onDismiss;
  final VoidCallback? onRetryPassword;
  final VoidCallback? onRetryDirect;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return ShadDialog.alert(
      title: Row(
        children: [
          Icon(LucideIcons.triangleAlert, size: 18, color: tokens.danger),
          const SizedBox(width: 8),
          Text(report.title),
        ],
      ),
      description: Text(report.summary),
      actions: [
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: onDismiss,
          child: const Text('关闭'),
        ),
        if (report.canRetryWithPassword && onRetryPassword != null)
          ShadButton.outline(
            size: ShadButtonSize.sm,
            onPressed: onRetryPassword,
            child: const Text('重新输入密码'),
          ),
        if (onRetryDirect != null)
          ShadButton(
            size: ShadButtonSize.sm,
            onPressed: onRetryDirect,
            child: const Text('重试连接'),
          ),
      ],
      child: Padding(
        padding: const EdgeInsets.symmetric(vertical: 8),
        child: Container(
          padding: const EdgeInsets.all(12),
          decoration: BoxDecoration(
            color: tokens.sidebarBg,
            borderRadius: BorderRadius.circular(8),
            border: Border.all(color: tokens.border),
          ),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              for (final reason in report.reasons)
                Padding(
                  padding: const EdgeInsets.symmetric(vertical: 3),
                  child: Row(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Padding(
                        padding: const EdgeInsets.only(top: 6),
                        child: Container(
                          width: 4,
                          height: 4,
                          decoration: BoxDecoration(
                            shape: BoxShape.circle,
                            color: tokens.textMuted,
                          ),
                        ),
                      ),
                      const SizedBox(width: 8),
                      Expanded(
                        child: Text(
                          reason,
                          style: TextStyle(
                            fontSize: 12.5,
                            height: 1.45,
                            color: tokens.textPrimary,
                          ),
                        ),
                      ),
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

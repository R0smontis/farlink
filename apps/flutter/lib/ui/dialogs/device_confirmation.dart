import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../widgets/windows_fluent.dart';

const _native = MethodChannel('cn.farlink.app/native');
final _pendingViews = <int>{};

/// Only an explicit confirmation from the same view authorizes an action.
/// A second click must not open another dialog for the same window.
Future<bool> showDeviceConfirmation({
  required BuildContext context,
  required String title,
  required String message,
  required WidgetBuilder fallback,
  ValueChanged<bool>? onSuppress,
  String confirmLabel = '确认',
}) async {
  Future<bool> legacy() async =>
      await showShadDialog<bool>(context: context, builder: fallback) == true;

  final windows = defaultTargetPlatform == TargetPlatform.windows;
  if (!windows && defaultTargetPlatform != TargetPlatform.macOS) {
    return legacy();
  }
  final id = View.of(context).viewId;
  if (!_pendingViews.add(id)) return false;
  try {
    if (windows) {
      bool suppress = false;
      final accepted = await Navigator.of(context).push<bool>(
        fluent.FluentDialogRoute<bool>(
          context: context,
          barrierDismissible: false,
          barrierLabel: '取消',
          transitionDuration: MediaQuery.disableAnimationsOf(context)
              ? Duration.zero
              : const Duration(milliseconds: 160),
          builder: (dialog) => WindowsFluent(
            child: StatefulBuilder(
              builder: (_, update) => fluent.ContentDialog(
                title: Text(
                  title,
                  style: const TextStyle(
                    fontSize: 17,
                    height: 1.35,
                    fontWeight: FontWeight.w600,
                  ),
                  maxLines: 2,
                  overflow: TextOverflow.ellipsis,
                ),
                content: SingleChildScrollView(
                  child: Column(
                    mainAxisSize: MainAxisSize.min,
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(message),
                      if (onSuppress != null) ...[
                        const SizedBox(height: 16),
                        fluent.Checkbox(
                          checked: suppress,
                          onChanged: (v) => update(() => suppress = v == true),
                          content: const Text('以后不再提示'),
                        ),
                      ],
                    ],
                  ),
                ),
                actions: [
                  fluent.Button(
                    autofocus: true,
                    onPressed: () => Navigator.pop(dialog, false),
                    child: const Text('取消'),
                  ),
                  fluent.FilledButton(
                    onPressed: () => Navigator.pop(dialog, true),
                    child: Text(confirmLabel),
                  ),
                ],
              ),
            ),
          ),
        ),
      );
      if (!context.mounted || accepted != true) return false;
      onSuppress?.call(suppress);
      return true;
    }
    final result = await _native
        .invokeMapMethod<String, bool>('showDeviceConfirmation', {
          'viewId': id,
          'title': title,
          'message': message,
          'dark':
              ShadTheme.maybeOf(context, listen: false)?.brightness ==
              Brightness.dark,
          'allowSuppression': onSuppress != null,
          if (confirmLabel != '确认') 'confirmLabel': confirmLabel,
        });
    if (!context.mounted || result?['confirmed'] != true) return false;
    onSuppress?.call(result?['suppress'] == true);
    return true;
  } on MissingPluginException {
    return context.mounted && await legacy();
  } on PlatformException {
    return false;
  } finally {
    _pendingViews.remove(id);
  }
}

Future<bool> confirmRemotePower({
  required BuildContext context,
  required String action,
  String? deviceName,
  required WidgetBuilder fallback,
}) => showDeviceConfirmation(
  context: context,
  title: defaultTargetPlatform == TargetPlatform.windows && deviceName != null
      ? '确认$action「$deviceName」？'
      : '被控端$action',
  confirmLabel: '确认$action',
  message: action == '锁定' ? '确定锁定被控端屏幕吗？' : '请确保已保存所有工作，确定$action吗？',
  fallback: fallback,
);

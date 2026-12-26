import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _native = MethodChannel('cn.farlink.app/native');
final _pendingViews = <int>{};

/// Keep the existing dialogs on other platforms and on older Mac runners.
/// AppKit owns dismissal once the sheet is shown. Only explicit confirmation
/// can authorize an action, even when the originating view is closed mid-sheet.
Future<bool> showDeviceConfirmation({
  required BuildContext context,
  required String title,
  required String message,
  required WidgetBuilder fallback,
  ValueChanged<bool>? onSuppress,
}) async {
  Future<bool> legacy() async =>
      await showShadDialog<bool>(context: context, builder: fallback) == true;

  if (defaultTargetPlatform != TargetPlatform.macOS) return legacy();
  final id = View.of(context).viewId;
  if (!_pendingViews.add(id)) return false;
  try {
    final result = await _native
        .invokeMapMethod<String, bool>('showDeviceConfirmation', {
          'viewId': id,
          'title': title,
          'message': message,
          'dark':
              ShadTheme.maybeOf(context, listen: false)?.brightness ==
              Brightness.dark,
          'allowSuppression': onSuppress != null,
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
  required WidgetBuilder fallback,
}) => showDeviceConfirmation(
  context: context,
  title: '被控端$action',
  message: action == '锁定' ? '确定锁定被控端屏幕吗？' : '请确保已保存所有工作，确定$action吗？',
  fallback: fallback,
);

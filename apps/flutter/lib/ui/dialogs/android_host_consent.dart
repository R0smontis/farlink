import 'dart:async';

import 'package:flutter/foundation.dart' show SynchronousFuture;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:prism_ui/prism_ui.dart' as prism;

const _channel = MethodChannel('cn.farlink.app/host-consent');

// FlClash v0.9.7 defaults. The upstream route reads its theme both when
// pushed (scrim) and from the navigator overlay (surface and actions).
class AndroidConsentTheme extends StatelessWidget {
  const AndroidConsentTheme({super.key, required this.child});

  final Widget child;

  static final _themes = <Brightness, prism.ThemeData>{};

  @override
  Widget build(BuildContext context) {
    final brightness = MediaQuery.platformBrightnessOf(context);
    final theme = _themes.putIfAbsent(
      brightness,
      () => prism.ThemeData(
        colorScheme: prism.seededColorScheme(
          seedColor: const Color(0xfff44847),
          brightness: brightness,
          style: prism.ColorStyle.vivid,
        ),
        fontFamilyFallback: prism.appFontFamilyFallback(
          platform: TargetPlatform.android,
          locales: WidgetsBinding.instance.platformDispatcher.locales,
        ),
      ),
    );
    // Leave the rest of Farlink's icon theme alone.
    return Localizations.override(
      context: context,
      delegates: const [_DialogStrings()],
      child: prism.Theme(
        data: theme,
        child: IconTheme(data: IconTheme.of(context), child: child),
      ),
    );
  }
}

/// Registered on the root route, independent of the animated host cards.
/// The activity owns the protected window, permission checks and ticket.
class AndroidHostConsent extends StatefulWidget {
  const AndroidHostConsent({super.key, required this.child});
  final Widget child;

  @override
  State<AndroidHostConsent> createState() => _AndroidHostConsentState();
}

class _ConsentRequest {
  _ConsentRequest(this.token);
  final int token;
  final detached = Completer<String?>();
  ModalRoute<Object?>? route;
  bool cancelled = false;

  void dismiss() {
    cancelled = true;
    final current = route;
    if (current != null && current.isActive) {
      current.navigator?.removeRoute(current);
    }
  }
}

class _AndroidHostConsentState extends State<AndroidHostConsent> {
  _ConsentRequest? _pending;

  @override
  void initState() {
    super.initState();
    _channel.setMethodCallHandler(_handle);
  }

  @override
  void dispose() {
    _channel.setMethodCallHandler(null);
    // App lock replaces the navigator. Disposing a route completes its
    // transition but does not resolve the Future returned by push().
    final pending = _pending;
    if (pending != null) {
      pending.cancelled = true;
      pending.detached.complete(null);
    }
    super.dispose();
  }

  Future<String?> _handle(MethodCall call) async {
    final args = call.arguments;
    if (!mounted || args is! Map || args['token'] is! int) return null;
    final token = args['token'] as int;
    if (call.method == 'dismiss') {
      if (_pending?.token == token) _pending?.dismiss();
      return null;
    }
    if (call.method != 'show') throw MissingPluginException();
    if (_pending != null || ModalRoute.isCurrentOf(context) != true) {
      return null;
    }
    final request = _pending = _ConsentRequest(token);
    try {
      final dialog = prism.showFloatingDialog<String>(
        context: context,
        dismissible: false,
        child: Builder(
          builder: (context) {
            request.route = ModalRoute.of(context);
            if (request.cancelled) {
              WidgetsBinding.instance.addPostFrameCallback(
                (_) => request.dismiss(),
              );
              return const SizedBox.shrink();
            }
            final scale = WidgetsBinding
                .instance
                .platformDispatcher
                .textScaleFactor
                .clamp(0.8, 1.4);
            return prism.MeasureScope(
              measure: prism.Measure.of(context, scale),
              child: MediaQuery(
                data: MediaQuery.of(
                  context,
                ).copyWith(textScaler: TextScaler.linear(scale)),
                child: DefaultSelectionStyle(
                  cursorColor: prism.Theme.of(context).colorScheme.primary,
                  selectionColor: prism.textSelectionColorOf(
                    prism.Theme.of(context).colorScheme,
                  ),
                  child: _ConsentAlert(args: args),
                ),
              ),
            );
          },
        ),
      );
      final choice = await Future.any([dialog, request.detached.future]);
      // Keep FLAG_SECURE until the last frame of the upstream exit animation.
      await request.route?.completed;
      return mounted && !request.cancelled ? choice : null;
    } finally {
      if (_pending == request) _pending = null;
    }
  }

  @override
  Widget build(BuildContext context) => widget.child;
}

class _ConsentAlert extends StatefulWidget {
  const _ConsentAlert({required this.args});
  final Map<dynamic, dynamic> args;

  @override
  State<_ConsentAlert> createState() => _ConsentAlertState();
}

class _ConsentAlertState extends State<_ConsentAlert> {
  bool _control = false;
  bool _audio = false;

  @override
  Widget build(BuildContext context) {
    final args = widget.args;
    final resume = args['resume'] == true;
    final watch = args['watch'] == true;
    final canControl = !watch && args['canControl'] == true;
    final enhanced = args['enhanced'] == true;
    final peer = args['peer'] as String;
    final details = resume
        ? '仅恢复本次连接的操作权限，可随时从通知栏停止。'
        : [
            enhanced ? '将通过 Shizuku 共享整个屏幕和通知。' : '对方将看到屏幕内容和通知。',
            '可随时从通知栏停止。',
            if (watch)
              '\n\n对方选择了观看模式，本次不接受远程操作。'
            else if (!canControl)
              '\n\n「${args["inputLabel"]}」未就绪，本次只能观看。请先开启辅助功能，再重新连接。',
          ].join();
    Widget action(String label, String decision) => prism.TextButton(
      onPressed: () {
        if (ModalRoute.isCurrentOf(context) == true) {
          final sendAudio =
              _audio &&
              !resume &&
              args['canAudio'] == true &&
              (decision == 'view' || decision == 'control');
          Navigator.of(context).pop(sendAudio ? '${decision}_audio' : decision);
        }
      },
      child: Text(label),
    );
    return prism.AlertDialog(
      title: resume ? '重新允许对方操作本机？' : '允许对方观看本机屏幕？',
      actions: [
        action(resume ? '保持仅观看' : '拒绝', 'cancel'),
        if (!resume && !watch && !canControl) action('去设置', 'settings'),
        if (resume)
          action('重新允许控制', 'control')
        else if (canControl && _control)
          action('允许控制', 'control')
        else
          action('仅观看', 'view'),
      ],
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          prism.SelectableText.rich(
            TextSpan(text: '连接方  \u2068$peer\u2069\n$details'),
            style: const TextStyle(overflow: TextOverflow.visible),
          ),
          if (!resume && args['canAudio'] == true)
            Row(
              children: [
                prism.Checkbox(
                  key: const ValueKey('host-audio-consent'),
                  value: _audio,
                  onChanged: (value) => setState(() => _audio = value == true),
                ),
                Expanded(
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onTap: () => setState(() => _audio = !_audio),
                    child: const Text('共享设备声音（仅游戏和媒体，不含麦克风）'),
                  ),
                ),
              ],
            ),
          if (_audio)
            Text(enhanced ? '需额外授权录音和系统屏幕共享。部分应用禁止采集声音。' : '需授权录音。部分应用禁止采集声音。'),
          if (canControl && !resume)
            Row(
              children: [
                prism.Checkbox(
                  value: _control,
                  onChanged: (v) => setState(() => _control = v == true),
                ),
                Expanded(
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onTap: () => setState(() => _control = !_control),
                    child: Text(
                      enhanced
                          ? '允许对方操作本机（含键盘和 Shizuku 按键，仅本次）'
                          : '允许对方操作本机（含键盘，仅本次，连接后返回桌面）',
                    ),
                  ),
                ),
              ],
            ),
        ],
      ),
    );
  }
}

// Prism delegates selection menus to the host application's locale.
class _DialogStrings extends LocalizationsDelegate<prism.UiLocalizations>
    implements prism.UiLocalizations {
  const _DialogStrings();

  @override
  bool isSupported(Locale locale) => true;
  @override
  Future<prism.UiLocalizations> load(Locale locale) => SynchronousFuture(this);
  @override
  bool shouldReload(_DialogStrings old) => false;
  @override
  String get back => '返回';
  @override
  String get cancel => '取消';
  @override
  String get clearSearch => '清除搜索';
  @override
  String get close => '关闭';
  @override
  String get copy => '复制';
  @override
  String get cut => '剪切';
  @override
  String get dialog => '对话框';
  @override
  String get hidePassword => '隐藏密码';
  @override
  String get more => '更多';
  @override
  String get noSearchResults => '没有搜索结果';
  @override
  String get paste => '粘贴';
  @override
  String get reset => '重置';
  @override
  String get select => '选择';
  @override
  String get search => '搜索';
  @override
  String get selectAll => '全选';
  @override
  String get showLess => '收起';
  @override
  String get showMore => '展开';
  @override
  String get showPassword => '显示密码';
  @override
  String get sort => '排序';
  @override
  String get submit => '提交';
}

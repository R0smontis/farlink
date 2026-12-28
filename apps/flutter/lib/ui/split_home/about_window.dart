import 'dart:io';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:url_launcher/url_launcher.dart';
import '../../core/farlink_controller.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../session/floating_ball.dart';

Future<void> showFarlinkAbout(BuildContext context, String version) async {
  if (!Platform.isAndroid &&
      !Platform.isIOS &&
      await FarlinkNativeBridge.openAboutWindow(version)) {
    return;
  }
  if (!context.mounted) return;
  await Navigator.of(context).push<void>(
    PageRouteBuilder(
      pageBuilder: (_, _, _) =>
          FarlinkAboutPage(version: version, standalone: false),
      transitionsBuilder: (_, animation, _, child) =>
          FadeTransition(opacity: animation, child: child),
    ),
  );
}

class FarlinkAboutPage extends ConsumerWidget {
  const FarlinkAboutPage({super.key, this.version, this.standalone = true});
  final String? version;
  final bool standalone;
  static const repository = 'https://github.com/R0smontis/farlink';
  static const links = {
    'github.com/R0smontis/farlink': repository,
    '使用指南': '$repository/blob/main/docs/USER_GUIDE.md',
    '《隐私政策》': '$repository/blob/main/PRIVACY.md',
    '《开源许可协议》': '$repository/blob/main/LICENSE',
    '第三方版权声明':
        'https://github.com/R0smontis/minirtc/blob/main/THIRD_PARTY_NOTICES.md',
  };
  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final t = FarlinkTokens.of(context);
    final build =
        version ??
        ref.watch(
          farlinkControllerProvider.select(
            (s) => s.snapshot.local.versionLabel,
          ),
        );
    void close() {
      if (standalone) {
        FarlinkNativeBridge.closeAboutWindow();
      } else {
        Navigator.of(context).maybePop();
      }
    }

    return CallbackShortcuts(
      bindings: {const SingleActivator(LogicalKeyboardKey.escape): close},
      child: Focus(
        autofocus: true,
        child: ColoredBox(
          color: t.workspaceBg,
          child: SafeArea(
            child: Stack(
              children: [
                Positioned.fill(
                  child: SingleChildScrollView(
                    child: Column(
                      children: [
                        const SizedBox(height: 49),
                        Row(
                          mainAxisAlignment: MainAxisAlignment.center,
                          children: [
                            const FarlinkLogoMark(size: 38),
                            const SizedBox(width: 7),
                            Text(
                              'Farlink',
                              style: TextStyle(
                                color: t.textPrimary,
                                fontSize: 24,
                                fontWeight: FontWeight.w700,
                                letterSpacing: -.4,
                              ),
                            ),
                          ],
                        ),
                        const SizedBox(height: 25),
                        Text(
                          'V$build',
                          style: TextStyle(
                            fontWeight: FontWeight.w500,
                            fontSize: 13,
                            color: t.textSecondary,
                          ),
                        ),
                        const SizedBox(height: 2),
                        for (final entry in links.entries) ...[
                          ShadButton.link(
                            height: 28,
                            padding: const EdgeInsets.symmetric(horizontal: 6),
                            onPressed: () async {
                              try {
                                if (await launchUrl(
                                  Uri.parse(entry.value),
                                  mode: LaunchMode.externalApplication,
                                )) {
                                  return;
                                }
                              } on PlatformException {
                                /* Offer the exact address below. */
                              }
                              if (!context.mounted) return;
                              await showShadDialog<void>(
                                context: context,
                                builder: (ctx) => ShadDialog(
                                  title: const Text('未能打开浏览器'),
                                  actions: [
                                    ShadButton.outline(
                                      onPressed: () => Clipboard.setData(
                                        ClipboardData(text: entry.value),
                                      ),
                                      child: const Text('复制地址'),
                                    ),
                                    ShadButton(
                                      onPressed: () => Navigator.of(ctx).pop(),
                                      child: const Text('关闭'),
                                    ),
                                  ],
                                  child: Text(entry.value),
                                ),
                              );
                            },
                            child: Text(
                              entry.key,
                              style: TextStyle(
                                color: t.brandBlue,
                                fontWeight: FontWeight.w500,
                                fontSize: 13,
                              ),
                            ),
                          ),
                          if (entry.value == repository)
                            const SizedBox(height: 12),
                        ],
                        const SizedBox(height: 32),
                      ],
                    ),
                  ),
                ),
                if (!standalone)
                  Positioned(
                    top: 6,
                    left: 6,
                    child: ShadIconButton.ghost(
                      onPressed: close,
                      icon: const Icon(LucideIcons.x, semanticLabel: '关闭'),
                    ),
                  ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

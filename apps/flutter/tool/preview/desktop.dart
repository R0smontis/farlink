import 'dart:convert';
import 'dart:io';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart' show LucideIcons;

import 'controller.dart';

/// Replaces only the video frame. The rest of the window (including watch
/// mode, annotations, zoom, control center and diagnostics) is the real UI.
class PreviewDesktop extends ConsumerWidget {
  const PreviewDesktop(this.controller, {super.key});
  final PreviewController controller;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final session = ref.watch(
      farlinkControllerProvider.select((s) => s.activeSession),
    );
    if (session == null) return const SizedBox.shrink();
    final device = ref
        .read(farlinkControllerProvider)
        .snapshot
        .devices
        .where((d) => d.id == session.remoteId)
        .firstOrNull;
    final wallpaper = device?.thumbnailPath ?? '';
    final apps = controller.apps.take(5).toList();
    final second = session.selectedDisplay != 0;
    return IgnorePointer(
      ignoring: session.watchOnly,
      child: DefaultTextStyle(
        style: const TextStyle(
          color: Color(0xFFFEFEFE),
          fontSize: 12,
          fontWeight: FontWeight.w500,
        ),
        child: Stack(
          fit: StackFit.expand,
          children: [
            DecoratedBox(
              decoration: BoxDecoration(
                gradient: const LinearGradient(
                  begin: Alignment.topLeft,
                  end: Alignment.bottomRight,
                  colors: [
                    Color(0xFF99C2DC),
                    Color(0xFF36569B),
                    Color(0xFF37265C),
                  ],
                ),
                image: wallpaper.isEmpty
                    ? null
                    : DecorationImage(
                        image: FileImage(File(wallpaper)),
                        fit: BoxFit.cover,
                        colorFilter: second
                            ? const ColorFilter.mode(
                                Color(0x9951399C),
                                BlendMode.color,
                              )
                            : null,
                      ),
              ),
            ),
            Positioned(
              left: 14,
              top: 16,
              bottom: 54,
              width: 78,
              child: ListView(
                padding: EdgeInsets.zero,
                children: [
                  for (final item in apps)
                    _DesktopIcon(item, () => controller.app.value = item.title),
                ],
              ),
            ),
            Center(
              child: ValueListenableBuilder(
                valueListenable: controller.app,
                builder: (context, title, _) {
                  if (title.isEmpty) return const SizedBox.shrink();
                  final item = controller.apps
                      .where((a) => a.title == title)
                      .firstOrNull;
                  return FractionallySizedBox(
                    widthFactor: .48,
                    heightFactor: .52,
                    child: Container(
                      decoration: BoxDecoration(
                        color: const Color(0xFFF7F8FC),
                        borderRadius: BorderRadius.circular(12),
                        boxShadow: const [
                          BoxShadow(
                            blurRadius: 32,
                            color: Color(0x55000000),
                            offset: Offset(0, 12),
                          ),
                        ],
                      ),
                      child: Column(
                        children: [
                          Row(
                            children: [
                              const SizedBox(width: 14),
                              Expanded(
                                child: Text(
                                  title,
                                  style: const TextStyle(
                                    color: Color(0xFF182239),
                                  ),
                                ),
                              ),
                              GestureDetector(
                                behavior: HitTestBehavior.opaque,
                                onTap: () => controller.app.value = '',
                                child: const Padding(
                                  padding: EdgeInsets.all(12),
                                  child: Icon(
                                    LucideIcons.x,
                                    color: Color(0xFF4E5A70),
                                    size: 16,
                                  ),
                                ),
                              ),
                            ],
                          ),
                          const SizedBox(
                            height: 1,
                            child: ColoredBox(
                              color: Color(0x15000000),
                              child: SizedBox.expand(),
                            ),
                          ),
                          Expanded(
                            child: Center(
                              child: Column(
                                mainAxisSize: MainAxisSize.min,
                                children: [
                                  if (item != null)
                                    Flexible(child: _icon(item, 68)),
                                  const SizedBox(height: 8),
                                  Text(
                                    title,
                                    style: const TextStyle(
                                      color: Color(0xFF162137),
                                      fontSize: 18,
                                    ),
                                  ),
                                  const Text(
                                    '应用预览',
                                    style: TextStyle(color: Color(0xFF586475)),
                                  ),
                                ],
                              ),
                            ),
                          ),
                        ],
                      ),
                    ),
                  );
                },
              ),
            ),
            Align(
              alignment: Alignment.bottomCenter,
              child: Container(
                height: 42,
                color: const Color(0xE7F1F5FB),
                child: Stack(
                  alignment: Alignment.center,
                  children: [
                    FittedBox(
                      fit: BoxFit.scaleDown,
                      child: Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          for (final item in apps)
                            GestureDetector(
                              onTap: () => controller.app.value = item.title,
                              child: Padding(
                                padding: const EdgeInsets.symmetric(
                                  horizontal: 8,
                                ),
                                child: _icon(item, 30),
                              ),
                            ),
                        ],
                      ),
                    ),
                    if (MediaQuery.sizeOf(context).width >= 570)
                      Align(
                        alignment: Alignment.centerLeft,
                        child: Padding(
                          padding: const EdgeInsets.only(left: 15),
                          child: Text(
                            '模拟桌面  ·  屏幕 ${session.selectedDisplay + 1}',
                            style: const TextStyle(
                              fontSize: 12,
                              color: Color(0xFF344159),
                            ),
                          ),
                        ),
                      ),
                  ],
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }
}

Widget _icon(QuickLaunchItem item, double size) => item.iconBase64.isNotEmpty
    ? Image.memory(base64Decode(item.iconBase64), width: size, height: size)
    : Image.asset('assets/app_icon.png', width: size, height: size);

class _DesktopIcon extends StatelessWidget {
  const _DesktopIcon(this.item, this.launch);
  final QuickLaunchItem item;
  final VoidCallback launch;
  @override
  Widget build(BuildContext context) => GestureDetector(
    behavior: HitTestBehavior.opaque,
    onDoubleTap: launch,
    child: Padding(
      padding: const EdgeInsets.symmetric(vertical: 9),
      child: Column(
        children: [
          _icon(item, 46),
          Text(
            item.title,
            style: const TextStyle(
              shadows: [
                Shadow(
                  blurRadius: 4,
                  color: Color(0xFF111524),
                  offset: Offset(0, 1),
                ),
              ],
            ),
          ),
        ],
      ),
    ),
  );
}

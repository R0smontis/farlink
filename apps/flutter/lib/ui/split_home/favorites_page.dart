import 'dart:math' as math;

import 'package:flutter/foundation.dart'
    show defaultTargetPlatform, TargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import '../widgets/macos_dialog_button.dart';
import 'home_devices_provider.dart';
import 'all_devices_page.dart';
import 'windows_home_layout.dart';

/// Favorites page faithfully matching `08-favorites-empty.png`:
/// - Top-right soft-gray `添加收藏设备` button
/// - Clean empty illustration + `暂无收藏` when empty, or favorite cards
class FavoritesPage extends ConsumerWidget {
  const FavoritesPage({
    super.key,
    this.addButtonInHeader = false,
    required this.onAddFavorite,
    required this.onOpenDevice,
    required this.onShowDeviceInfo,
    this.onEditPreferences,
  });

  final bool addButtonInHeader;
  final VoidCallback onAddFavorite;
  final void Function(DeviceEntry device) onOpenDevice;
  final void Function(DeviceEntry device) onShowDeviceInfo;
  final void Function(DeviceEntry device)? onEditPreferences;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final favoriteIds = ref.watch(
      farlinkControllerProvider.select((value) => value.favoriteDeviceIds),
    );
    final tokens = FarlinkTokens.of(context);
    final macOS = defaultTargetPlatform == TargetPlatform.macOS;
    final light = macOS && tokens.workspaceBg == FarlinkTokens.light.workspaceBg;
    final emptyTitleColor = light ? const Color(0xFF1A1A1A) : tokens.textPrimary;
    final cardSpacing = WindowsHome.enabled
        ? const EdgeInsets.only(bottom: WindowsHome.rowGap)
        : macOS
        ? const EdgeInsets.only(bottom: 8)
        : const EdgeInsets.only(bottom: 10);
    final favs = ref
        .watch(homeDeviceListProvider)
        .where((d) => favoriteIds.contains(d.id))
        .toList();

    final addButton = macOS
        ? MacDialogButton('添加收藏设备', onAddFavorite, minWidth: 120)
        : GestureDetector(
            onTap: onAddFavorite,
            child: MouseRegion(
              cursor: WindowsHome.enabled
                  ? SystemMouseCursors.basic
                  : SystemMouseCursors.click,
              child: Container(
                height: 34,
                padding: const EdgeInsets.symmetric(horizontal: 14),
                alignment: Alignment.center,
                decoration: BoxDecoration(
                  color: tokens.softButtonBg,
                  borderRadius: farlinkButtonRadius,
                ),
                child: Text(
                  '添加收藏设备',
                  style: TextStyle(
                    fontSize: 12.5,
                    fontWeight: FontWeight.w500,
                    color: tokens.textPrimary,
                  ),
                ),
              ),
            ),
          );

    Widget centeredEmptyState({required Widget child}) => Center(
      child: macOS || WindowsHome.enabled
          ? SingleChildScrollView(child: child)
          : child,
    );

    return _pagePadding(
      macOS: macOS,
      empty: favs.isEmpty,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          if (macOS)
            Align(alignment: Alignment.centerRight, child: addButton)
          else if (!addButtonInHeader)
            Row(children: [const Spacer(), addButton]),
          Expanded(
            child: favs.isEmpty
                ? centeredEmptyState(
                    child: Column(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        if (HomeIcon.isMobile(context)) ...[
                          Container(
                            width: 68,
                            height: 68,
                            decoration: BoxDecoration(
                              color: tokens.keycapBg,
                              borderRadius: BorderRadius.circular(18),
                            ),
                            child: HomeIcon(
                              HomeGlyph.emptyFavorites,
                              size: 32,
                              color: tokens.brandBlue,
                            ),
                          ),
                          const SizedBox(height: 14),
                        ] else if (macOS)
                          const _MacEmptyFavorites()
                        else
                          const HomeIcon(HomeGlyph.emptyFavorites, width: 140, size: 100),
                        Text(
                          '暂无收藏',
                          textAlign: macOS ? TextAlign.center : null,
                          style: TextStyle(
                            fontSize: WindowsHome.enabled
                                ? 16
                                : macOS
                                ? 13
                                : 14,
                            height: macOS ? 20 / 13 : null,
                            color: macOS || WindowsHome.enabled
                                ? emptyTitleColor
                                : tokens.textSecondary,
                          ),
                        ),
                      ],
                    ),
                  )
                : ListView(
                    padding: macOS
                        ? const EdgeInsets.only(top: 9, bottom: 28)
                        : const EdgeInsets.only(top: 16),
                    children: [
                      for (final d in favs)
                        Padding(
                          padding: cardSpacing,
                          child: AllDevicesCardRow(
                            device: d,
                            isLocal: false,
                            onInfo: () => onShowDeviceInfo(d),
                            onEditPreferences: onEditPreferences == null
                                ? null
                                : () => onEditPreferences!(d),
                            onOpen: () => onOpenDevice(d),
                          ),
                        ),
                    ],
                  ),
          ),
        ],
      ),
    );
  }

  Widget _pagePadding({
    required bool macOS,
    required bool empty,
    required Widget child,
  }) {
    if (WindowsHome.enabled) {
      return LayoutBuilder(
        builder: (context, constraints) => Padding(
          padding: EdgeInsets.symmetric(
            horizontal: WindowsHome.gutter(constraints.maxWidth),
          ),
          child: Padding(
            padding: EdgeInsets.only(
              bottom: empty && addButtonInHeader ? 114 : 0,
            ),
            child: child,
          ),
        ),
      );
    }
    if (!macOS) {
      return Padding(
        padding: const EdgeInsets.fromLTRB(38, 20, 38, 36),
        child: child,
      );
    }
    return LayoutBuilder(
      builder: (context, constraints) {
        final gutter = math.max(
          math.min(40.0, constraints.maxWidth / 12),
          (constraints.maxWidth - 760) / 2,
        );
        // The button includes 5 pt above and below its visible background.
        return Padding(
          padding: EdgeInsets.fromLTRB(gutter, 9, gutter, empty ? 13 : 0),
          child: child,
        );
      },
    );
  }
}


class _MacEmptyFavorites extends StatelessWidget {
  const _MacEmptyFavorites();

  @override
  Widget build(BuildContext context) => ExcludeSemantics(
    child: SizedBox(
      width: 140,
      height: 100,
      child: CustomPaint(
        painter: const _FavoriteBox(),
        child: Align(
          alignment: const Alignment(.04, .32),
          child: Image.asset('assets/app_icon.png', width: 24, height: 24,
              color: const Color(0xFAFFFFFF)),
        ),
      ),
    ),
  );
}

class _FavoriteBox extends CustomPainter {
  const _FavoriteBox();

  @override
  void paint(Canvas canvas, Size size) {
    canvas.drawOval(
      const Rect.fromLTWH(24, 74, 92, 9),
      Paint()..color = const Color(0x163784DD),
    );
    void face(List<Offset> points, Color start, Color end) {
      final path = Path()..addPolygon(points, true);
      canvas.drawPath(path, Paint()..shader = LinearGradient(
        begin: Alignment.topCenter, end: Alignment.bottomCenter, colors: [start, end],
      ).createShader(path.getBounds()));
    }
    face(const [Offset(38, 36),Offset(50, 22),Offset(95, 22),Offset(105, 36)],
        const Color(0xFF90CBFF),const Color(0xFF438DE6));
    face(const [Offset(38, 36),Offset(105, 36),Offset(100, 77),Offset(43, 77)],
        const Color(0xFF85C9FF),const Color(0xFF3D85F3));
    face(const [Offset(38, 36),Offset(105, 36),Offset(113, 48),Offset(30, 48)],
        const Color(0xFFDAF1FF),const Color(0xFFA1D2FF));
  }

  @override
  bool shouldRepaint(_FavoriteBox oldDelegate) => false;
}

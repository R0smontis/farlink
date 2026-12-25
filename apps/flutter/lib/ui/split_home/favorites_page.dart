import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'home_devices_provider.dart';
import 'all_devices_page.dart';

/// Favorites page faithfully matching `08-favorites-empty.png`:
/// - Top-right soft-gray `添加收藏设备` button
/// - Clean empty illustration + `暂无收藏` when empty, or favorite cards
class FavoritesPage extends ConsumerWidget {
  const FavoritesPage({
    super.key,
    required this.onAddFavorite,
    required this.onOpenDevice,
    required this.onShowDeviceInfo,
    this.onEditPreferences,
  });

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
    final favs = ref
        .watch(homeDeviceListProvider)
        .where((d) => favoriteIds.contains(d.id))
        .toList();

    return Padding(
      padding: const EdgeInsets.fromLTRB(38, 20, 38, 36),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              const Spacer(),
              GestureDetector(
                onTap: onAddFavorite,
                child: MouseRegion(
                  cursor: SystemMouseCursors.click,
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
              ),
            ],
          ),
          Expanded(
            child: favs.isEmpty
                ? Center(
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
                        ] else
                          const HomeIcon(HomeGlyph.emptyFavorites, width: 140, size: 100),
                        Text(
                          '暂无收藏',
                          style: TextStyle(
                            fontSize: 14,
                            color: tokens.textSecondary,
                          ),
                        ),
                      ],
                    ),
                  )
                : ListView(
                    padding: const EdgeInsets.only(top: 16),
                    children: [
                      for (final d in favs)
                        Padding(
                          padding: const EdgeInsets.only(bottom: 10),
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
}

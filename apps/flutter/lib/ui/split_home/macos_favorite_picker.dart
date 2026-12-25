import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'split_home_sidebar.dart' show PlatformRoundedTile;

/// Shows devices already available to the current user.
class MacFavoritePicker extends StatefulWidget {
  const MacFavoritePicker({
    super.key,
    required this.candidates,
    required this.favorites,
    required this.onToggle,
  });

  static bool get enabled => defaultTargetPlatform == TargetPlatform.macOS;

  final List<DeviceEntry> candidates;
  final Set<String> favorites;
  final ValueChanged<String> onToggle;

  @override
  State<MacFavoritePicker> createState() => _MacFavoritePickerState();
}

class _MacFavoritePickerState extends State<MacFavoritePicker> {
  String _query = '';

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final matches = _query.isEmpty
        ? widget.candidates
        : widget.candidates
              .where(
                (d) =>
                    d.displayName.toLowerCase().contains(_query) ||
                    d.id.toLowerCase().contains(_query),
              )
              .toList(growable: false);
    return Padding(
      padding: const EdgeInsets.all(12),
      child: ShadDialog(
        constraints: const BoxConstraints(maxWidth: 496, maxHeight: 336),
        closeIcon: const SizedBox.shrink(),
        radius: BorderRadius.circular(16),
        border: const Border(),
        backgroundColor: tokens.workspaceBg,
        padding: EdgeInsets.zero,
        removeBorderRadiusWhenTiny: false,
        scrollable: false,
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Padding(
              padding: const EdgeInsets.all(20),
              child: Wrap(
                alignment: WrapAlignment.spaceBetween,
                crossAxisAlignment: WrapCrossAlignment.center,
                spacing: 10,
                runSpacing: 6,
                children: [
                  Text(
                    '添加收藏设备',
                    style: TextStyle(
                      color: tokens.textPrimary,
                      fontWeight: FontWeight.w600,
                      fontSize: 16,
                    ),
                  ),
                  if (widget.candidates.isNotEmpty)
                    SizedBox(
                      width: 186,
                      child: ShadInput(
                        onChanged: (text) =>
                            setState(() => _query = text.trim().toLowerCase()),
                        placeholder: const Text('设备名称或 ID'),
                        leading: HomeIcon(
                          HomeGlyph.search,
                          size: 14,
                          color: tokens.textMuted,
                        ),
                        padding: const EdgeInsets.symmetric(
                          horizontal: 8,
                          vertical: 4,
                        ),
                        style: const TextStyle(fontSize: 13),
                      ),
                    ),
                ],
              ),
            ),
            Expanded(
              child: Container(
                margin: const EdgeInsets.fromLTRB(20, 0, 20, 20),
                padding: const EdgeInsets.symmetric(horizontal: 10),
                decoration: BoxDecoration(
                  color: dark ? tokens.cardBg : const Color(0xFFF9F9F9),
                  borderRadius: BorderRadius.circular(6),
                  border: Border.all(color: tokens.separator),
                ),
                child: matches.isEmpty
                    ? Center(
                        child: Text(_query.isEmpty ? '暂无可收藏设备' : '未找到匹配的设备'),
                      )
                    : ListView.separated(
                        padding: EdgeInsets.zero,
                        itemCount: matches.length,
                        separatorBuilder: (_, _) =>
                            Container(height: .5, color: tokens.separator),
                        itemBuilder: (_, index) {
                          final device = matches[index];
                          return Padding(
                            padding: const EdgeInsets.symmetric(vertical: 3),
                            child: Row(
                              children: [
                                PlatformRoundedTile(
                                  device: device,
                                  size: 22,
                                  active:
                                      device.online ||
                                      device.connected ||
                                      (device.lan && !device.presenceKnown),
                                ),
                                const SizedBox(width: 8),
                                Expanded(
                                  child: Text(
                                    device.displayName.isEmpty
                                        ? device.id
                                        : device.displayName,
                                    maxLines: 1,
                                    overflow: TextOverflow.ellipsis,
                                    style: TextStyle(
                                      color: tokens.textPrimary,
                                      fontSize: 13,
                                    ),
                                  ),
                                ),
                                ShadButton.ghost(
                                  size: ShadButtonSize.sm,
                                  height: 30,
                                  onPressed: () => widget.onToggle(device.id),
                                  child: Text(
                                    widget.favorites.contains(device.id)
                                        ? '取消收藏'
                                        : '收藏',
                                  ),
                                ),
                              ],
                            ),
                          );
                        },
                      ),
              ),
            ),
            Container(height: .5, color: tokens.separator),
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 20, vertical: 14),
              child: Align(
                alignment: Alignment.centerRight,
                child: ShadButton.outline(
                  width: 72,
                  height: 28,
                  backgroundColor: tokens.softButtonBg,
                  onPressed: () => Navigator.of(context).pop(),
                  child: const Text('完成'),
                ),
              ),
            ),
          ],
        ),
      ),
    );
  }
}

import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import '../widgets/android_icon.dart';
import 'split_home_sidebar.dart';

/// Metrics for the Android phone shell. Insets are provided by SafeArea.
class AndroidStyle {
  AndroidStyle.of(BuildContext context)
    : tokens = FarlinkTokens.of(context),
      dark = ShadTheme.of(context).brightness == Brightness.dark;
  final FarlinkTokens tokens;
  final bool dark;

  Color get canvas => dark ? tokens.workspaceBg : const Color(0xfff0f4f7);
  Color get surface => dark ? tokens.cardBg : const Color(0xffffffff);
  Color get bar => dark ? tokens.sidebarBg : const Color(0xfff7fafb);
  Color get soft => dark ? tokens.softButtonBg : const Color(0xffe6eaed);
  Color get line => dark ? tokens.separator : const Color(0xffe7eaed);
  Color get title => dark ? tokens.textPrimary : const Color(0xff17191c);
  Color get secondary => dark ? tokens.textSecondary : const Color(0xff606368);
  Color get icon => dark ? tokens.textMuted : const Color(0xffa4a7ac);
  Color get blue => tokens.brandBlue == const Color(0xff2563eb)
      ? const Color(0xff377bff)
      : tokens.brandBlue;

  static const radius = BorderRadius.all(Radius.circular(10));
  static const margin = EdgeInsets.symmetric(horizontal: 16);
  TextStyle text(double size, {Color? color, FontWeight? weight}) => TextStyle(
    fontSize: size,
    height: 1.3,
    fontWeight: weight ?? FontWeight.w400,
    color: color ?? title,
  );
}

class AndroidPageHeader extends StatelessWidget {
  const AndroidPageHeader(this.title, {super.key, this.onBack, this.action});
  final String title;
  final VoidCallback? onBack;
  final Widget? action;

  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    final root = onBack == null;
    final label = Semantics(
      header: true,
      child: Text(
        title,
        maxLines: 1,
        overflow: TextOverflow.ellipsis,
        style: s.text(root ? 22 : 17, weight: FontWeight.w600),
      ),
    );
    return SizedBox(
      height: 64,
      child: root
          ? Padding(
              padding: AndroidStyle.margin,
              child: Row(
                children: [
                  Expanded(child: label),
                  ?action,
                ],
              ),
            )
          : Stack(
              alignment: Alignment.center,
              children: [
                Align(
                  alignment: Alignment.centerLeft,
                  child: AndroidBack(onTap: onBack!),
                ),
                Padding(
                  padding: EdgeInsets.symmetric(
                    horizontal: action == null ? 48 : 86,
                  ),
                  child: label,
                ),
                if (action != null)
                  Align(
                    alignment: Alignment.centerRight,
                    child: Padding(
                      padding: const EdgeInsets.only(right: 16),
                      child: action,
                    ),
                  ),
              ],
            ),
    );
  }
}

class AndroidBack extends StatelessWidget {
  const AndroidBack({super.key, required this.onTap});
  final VoidCallback onTap;
  @override
  Widget build(BuildContext context) => Semantics(
    button: true,
    label: '返回',
    child: GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTap: onTap,
      child: SizedBox(
        width: 44,
        height: 48,
        child: Align(
          alignment: const Alignment(-.45, 0),
          child: AndroidIcon(
            'arrow_left_black_30',
            size: 30,
            color: AndroidStyle.of(context).title,
          ),
        ),
      ),
    ),
  );
}

class AndroidGroup extends StatelessWidget {
  const AndroidGroup({
    super.key,
    required this.children,
    this.indent = 48,
    this.shadedRows = 0,
  });
  final List<Widget> children;
  final int shadedRows;
  final double indent;
  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    return ClipRRect(
      borderRadius: AndroidStyle.radius,
      child: ColoredBox(
        color: s.surface,
        child: Column(
          children: [
            for (var i = 0; i < children.length; i++) ...[
              if (i > 0)
                ColoredBox(
                  color: i < shadedRows ? s.soft : s.surface,
                  child: Container(
                    margin: EdgeInsets.only(left: indent),
                    height: 1,
                    color: i < shadedRows
                        ? s.title.withValues(alpha: .08)
                        : s.line,
                  ),
                ),
              children[i],
            ],
          ],
        ),
      ),
    );
  }
}

class AndroidRow extends StatelessWidget {
  const AndroidRow(
    this.label, {
    super.key,
    required this.leading,
    this.onTap,
    this.detail,
    this.trailing,
    this.emphasized = false,
    this.editing = false,
    this.onLongPress,
  });
  final Widget leading;
  final String label;
  final Widget? detail;
  final Widget? trailing;
  final VoidCallback? onTap;
  final VoidCallback? onLongPress;
  final bool emphasized, editing;
  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    return Semantics(
      button: !editing,
      enabled: editing ? null : onTap != null,
      child: GestureDetector(
        onTap: onTap,
        onLongPress: onLongPress,
        behavior: HitTestBehavior.opaque,
        child: ColoredBox(
          color: emphasized ? s.soft : s.surface,
          child: Opacity(
            opacity: onTap == null && !editing ? .38 : 1,
            child: Container(
              constraints: const BoxConstraints(minHeight: 51),
              padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 8),
              child: Row(
                children: [
                  leading,
                  const SizedBox(width: 12),
                  Expanded(
                    child: Row(
                      children: [
                        Flexible(
                          child: Text(
                            label,
                            style: s.text(15),
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                          ),
                        ),
                        if (detail != null) ...[
                          const SizedBox(width: 7),
                          detail!,
                        ],
                      ],
                    ),
                  ),
                  const SizedBox(width: 8),
                  trailing ??
                      AndroidIcon(
                        'arrow_right_grey_16',
                        color: s.dark ? s.icon : const Color(0xff45474c),
                        size: 16,
                      ),
                ],
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class AndroidPlatformBadge extends StatelessWidget {
  const AndroidPlatformBadge(
    this.device, {
    super.key,
    this.size = 16,
    this.active = true,
  });
  final DeviceEntry device;
  final double size;
  final bool active;
  @override
  Widget build(BuildContext context) {
    final system = switch (device.platform.toLowerCase()) {
      'windows' || 'win' => 'win',
      'macos' || 'mac' => 'mac',
      'android' => 'android',
      'ios' => 'iphone',
      'linux' => 'linux',
      _ => null,
    };
    if (system == null) {
      return PlatformRoundedTile(device: device, size: size, active: active);
    }
    final suffix = !active
        ? '_offline'
        : size <= 16
        ? '_online'
        : '';
    return AndroidIcon('device_type_$system$suffix', size: size);
  }
}

class AndroidGlyph extends StatelessWidget {
  const AndroidGlyph(
    this.glyph, {
    super.key,
    required this.size,
    required this.color,
  });
  final HomeGlyph glyph;
  final double size;
  final Color color;
  @override
  Widget build(BuildContext context) {
    final name = switch (glyph) {
      HomeGlyph.shutdown => 'tool_shutdown',
      HomeGlyph.reboot => 'tool_reboot',
      HomeGlyph.wake || HomeGlyph.moreWake => 'tool_wake_on_lan',
      HomeGlyph.viewMode || HomeGlyph.moreViewMode => 'tool_view_mode',
      HomeGlyph.fileTransfer ||
      HomeGlyph.moreFileTransfer => 'tool_file_transfer',
      HomeGlyph.titleMore => 'more_vertical_black_20',
      HomeGlyph.tools => 'grid_more_black_20',
      _ => null,
    };
    return name == null
        ? HomeIcon(glyph, size: size, color: color)
        : AndroidIcon(name, size: size, color: color);
  }
}

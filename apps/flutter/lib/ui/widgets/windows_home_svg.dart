import 'package:flutter/widgets.dart';
import 'package:flutter_svg/flutter_svg.dart';

/// A Windows asset may be missing from a simulated target's host bundle.
/// The parent supplies semantics and can constrain the artwork to its hit box.
class WindowsHomeSvg extends StatelessWidget {
  const WindowsHomeSvg(
    this.name, {
    super.key,
    this.color,
    this.colorMapper,
    this.width,
    this.height,
    this.fit = BoxFit.contain,
    this.fallback = const SizedBox.shrink(),
  });

  final String name;
  final Color? color;
  final ColorMapper? colorMapper;
  final double? width;
  final double? height;
  final BoxFit fit;
  final Widget fallback;

  static String variant(WidgetState? state) => switch (state) {
    WidgetState.disabled => 'disabled',
    WidgetState.pressed => 'clicked',
    WidgetState.hovered => 'hover',
    _ => 'normal',
  };

  @override
  Widget build(BuildContext context) {
    final icon = SvgPicture.asset(
      'assets/windows_icons/win_home_$name.svg',
      fit: fit,
      colorMapper: colorMapper,
      excludeFromSemantics: true,
      colorFilter: color == null
          ? null
          : ColorFilter.mode(color!, BlendMode.srcIn),
      errorBuilder: (_, _, _) => fallback,
    );
    if (width == null && height == null) return icon;
    return SizedBox(width: width, height: height, child: icon);
  }
}

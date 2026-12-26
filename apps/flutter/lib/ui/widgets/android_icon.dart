import 'package:flutter/widgets.dart';

/// The Android asset directory is excluded from other platform bundles.
class AndroidIcon extends StatelessWidget {
  const AndroidIcon(this.name, {super.key, this.size = 24, this.color});
  final String name;
  final double size;
  final Color? color;

  @override
  Widget build(BuildContext context) => Image.asset(
    'assets/android_icons/$name.png',
    width: size,
    height: size,
    color: color,
    fit: BoxFit.contain,
    filterQuality: FilterQuality.high,
    excludeFromSemantics: true,
  );
}

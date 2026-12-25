import 'dart:ui' show ImageFilter;

import 'package:flutter/rendering.dart' show PlatformViewHitTestBehavior;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

const _native = MethodChannel('cn.farlink.app/native');

/// Local presentation settings shared by macOS windows. Older runners and
/// widget tests can still render the interface without a native bridge.
Future<String?> macInterfacePreference(String key, [String? value]) async {
  try {
    return await _native.invokeMethod<String>('macInterfacePreference', {
      'key': key,
      if (value != null) 'value': value,
    });
  } on MissingPluginException {
    return null;
  } on PlatformException {
    return null;
  }
}

Future<bool> _probeGlass() async {
  try {
    return await _native.invokeMethod<bool>('macGlassSupported') ?? false;
  } on MissingPluginException {
    return false;
  } on PlatformException {
    return false;
  }
}

class MacGlassSurface extends StatelessWidget {
  const MacGlassSurface({
    super.key,
    required this.child,
    required this.radius,
    required this.color,
    this.opacity,
    this.capsule = false,
  });

  final Widget child;
  final double radius;
  final Color color;
  final double? opacity;
  final bool capsule;
  static final _available = _probeGlass();

  @override
  Widget build(BuildContext context) {
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final corners = BorderRadius.circular(radius);
    return DecoratedBox(
      decoration: BoxDecoration(
        borderRadius: corners,
        boxShadow: [
          BoxShadow(
            color: Color(capsule ? 0x0A000000 : 0x24000000),
            blurRadius: capsule ? 7 : 16,
            offset: Offset(0, capsule ? 2 : 6),
          ),
        ],
      ),
      child: Stack(
        children: [
          Positioned.fill(
            child: IgnorePointer(
              child: FutureBuilder<bool>(
                future: _available,
                builder: (context, ready) {
                  final native = ready.data == true;
                  final fill = color.withValues(
                    alpha: opacity ?? (native ? 0 : .87),
                  );
                  final layer = DecoratedBox(
                    decoration: BoxDecoration(
                      borderRadius: corners,
                      color: fill,
                      border: Border.all(
                        width: .5,
                        color: dark
                            ? const Color(0x36FFFFFF)
                            : const Color(0x21000000),
                      ),
                    ),
                  );
                  if (!native) {
                    return ClipRRect(
                      borderRadius: corners,
                      child: BackdropFilter(
                        filter: ImageFilter.blur(sigmaX: 19, sigmaY: 19),
                        child: layer,
                      ),
                    );
                  }
                  return Stack(
                    fit: StackFit.expand,
                    children: [
                      AppKitView(
                        key: ValueKey((dark, radius)),
                        viewType: 'cn.farlink.app/glass',
                        hitTestBehavior:
                            PlatformViewHitTestBehavior.transparent,
                        creationParamsCodec: const StandardMessageCodec(),
                        creationParams: {'radius': radius, 'dark': dark},
                      ),
                      layer,
                    ],
                  );
                },
              ),
            ),
          ),
          child,
        ],
      ),
    );
  }
}

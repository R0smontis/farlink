import 'package:flutter/widgets.dart';

import 'home_icon.dart';

/// Mount only while busy. Use a null [semanticLabel] if adjacent text already
/// describes the operation.
class HomeSpinner extends StatefulWidget {
  const HomeSpinner({
    super.key,
    this.size = 16,
    this.color,
    this.semanticLabel = '加载中',
  });

  final double size;
  final Color? color;
  final String? semanticLabel;

  @override
  State<HomeSpinner> createState() => _HomeSpinnerState();
}

class _HomeSpinnerState extends State<HomeSpinner>
    with SingleTickerProviderStateMixin {
  late final _turns = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 900),
  );

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    // SingleTickerProviderStateMixin also mutes ticks in hidden routes.
    if (MediaQuery.maybeDisableAnimationsOf(context) == true) {
      _turns.stop();
    } else if (!_turns.isAnimating) {
      _turns.repeat();
    }
  }

  @override
  void dispose() {
    _turns.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => Semantics(
    label: widget.semanticLabel,
    liveRegion: widget.semanticLabel != null,
    excludeSemantics: true,
    child: RepaintBoundary(
      child: RotationTransition(
        turns: _turns,
        child: HomeIcon(
          HomeGlyph.loading,
          size: widget.size,
          color: widget.color,
        ),
      ),
    ),
  );
}

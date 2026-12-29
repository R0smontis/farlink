import 'dart:async';
import 'package:flutter/widgets.dart';

import '../../theme/farlink_theme.dart';

class SessionElapsed extends StatefulWidget {
  const SessionElapsed(this.seconds, {super.key, this.style});
  final int seconds;
  final TextStyle? style;
  @override
  State<SessionElapsed> createState() => _ElapsedState();
}

class _ElapsedState extends State<SessionElapsed> {
  final _clock = Stopwatch()..start();
  Timer? _timer;
  @override
  void initState() {
    super.initState();
    _timer = Timer.periodic(const Duration(seconds: 1), (_) => setState(() {}));
  }

  @override
  void didUpdateWidget(SessionElapsed oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.seconds != widget.seconds) _clock.reset();
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final time = Duration(seconds: widget.seconds + _clock.elapsed.inSeconds);
    final label = [
      time.inHours,
      time.inMinutes % 60,
      time.inSeconds % 60,
    ].map((n) => n.toString().padLeft(2, '0')).join(':');
    return Text(
      label,
      style: TextStyle(
        fontSize: 12,
        color: FarlinkTokens.of(context).textSecondary,
        fontFeatures: const [FontFeature.tabularFigures()],
      ).merge(widget.style),
    );
  }
}

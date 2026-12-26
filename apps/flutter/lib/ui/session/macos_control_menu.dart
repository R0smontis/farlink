part of 'control_center_menu.dart';

const _menuChannel = MethodChannel('cn.farlink.app/control-menu');

// Probe once per engine. Older macOS runners and platforms without AppKit
// keep the in-window renderer, including all its keyboard and touch handling.
final macControlMenuAvailable = FutureProvider<bool>((ref) async {
  if (defaultTargetPlatform != TargetPlatform.macOS) return false;
  try {
    return await _menuChannel.invokeMethod<bool>('available') == true;
  } on MissingPluginException {
    return false;
  } on PlatformException {
    return false;
  }
});

typedef _MacRow = Map<String, Object?>;

/// Capture presentation data only. Callbacks stay in the session widget and
/// are looked up again in the latest model after AppKit has ended tracking.
class _MacControlTree {
  _MacControlTree(List<_MenuItem> root, this.groups, this.details) {
    rows = _encode(root, 'main');
  }

  final List<_MenuItem> Function(_Group) groups;
  final List<_MenuItem> Function(_SubGroup) details;
  late final List<_MacRow> rows;
  final actions = <String, VoidCallback>{};
  final sliders = <String, _Range>{};
  final modeMenus = <String, List<_MacRow>>{};

  List<_MacRow> _encode(List<_MenuItem> entries, String branch) {
    final result = <_MacRow>[];
    for (final (index, entry) in entries.indexed) {
      // Include the slot and its identity. A change in conditional rows must
      // never turn, for example, a pending lock request into a power action.
      final slot = '$branch/$index';
      switch (entry) {
        case _Separator():
          result.add({'type': 'separator'});
        case _Heading():
          result.add({'type': 'heading', 'label': entry.label});
        case _FlutterOnly():
          continue;
        case _Range():
          sliders[branch] = entry;
          result.add({
            'type': 'slider',
            'id': branch,
            'label': entry.label,
            'value': entry.value,
            'min': entry.min,
            'max': entry.max,
            'unit': entry.unit,
          });
        case _Choices():
          for (final (label, checked, choose) in entry.options) {
            final id = '$slot/$label';
            actions[id] = choose;
            result.add({
              'id': id,
              'label': label,
              'enabled': true,
              'checked': checked,
            });
          }
        case _Command():
          final id = '$slot/${entry.label}';
          final icon = _macMenuIcons[entry.icon];
          final action = entry.action;
          if (action != null) actions[id] = action;
          final group = entry.group;
          final detail = entry.detail;
          List<_MacRow>? children;
          if (group != null) {
            children = _encode(groups(group), group.name);
          } else if (detail != null) {
            children = _encode(details(detail), detail.name);
            if (detail == _SubGroup.displayResolution ||
                detail == _SubGroup.displayRefreshRate ||
                detail == _SubGroup.displayScale) {
              modeMenus[detail.name] = children;
            }
          }
          result.add({
            'id': id,
            'label': entry.label,
            'enabled': children != null || action != null,
            'checked': ?entry.checked,
            'tag': ?entry.inlineTag,
            'subtitle': ?entry.subtitle,
            'shortcut': ?entry.shortcut,
            'icon': ?icon?.assetPath,
            'symbol': ?entry.macSymbol,
            if (entry.danger) 'destructive': true,
            'branch': ?(detail?.name ?? group?.name),
            'children': ?children,
          });
      }
    }
    return result;
  }
}

class _MacControlPopup extends StatefulWidget {
  const _MacControlPopup({
    required this.anchor,
    required this.fromBall,
    required this.dark,
    required this.opacity,
    required this.viewId,
    required this.session,
    required this.tree,
    required this.onDismiss,
    required this.onUnavailable,
  });

  final Rect anchor;
  final bool fromBall;
  final bool dark;
  final int opacity;
  final int viewId;
  final RemoteSessionState session;
  final _MacControlTree tree;
  final VoidCallback onDismiss;
  final VoidCallback onUnavailable;

  @override
  State<_MacControlPopup> createState() => _MacControlPopupState();
}

class _MacControlPopupState extends State<_MacControlPopup> {
  static int _nextToken = 0;
  static int? _owner;
  final int _token = ++_nextToken;
  bool _tracking = false;
  final _sentSliderValues = <String, double>{};

  static Object _identity(RemoteSessionState? s) => (
    s?.remoteId,
    s?.media.binding,
    s?.watchOnly,
    s?.viewOnlyLocked,
    s?.isConnected,
    s?.displays.binding,
    s?.displays.received,
    s?.displays.revision,
  );
  late final Object _initial;

  bool get _valid =>
      mounted &&
      _owner == _token &&
      _tracking &&
      _initial ==
          _identity(
            ProviderScope.containerOf(
              context,
              listen: false,
            ).read(farlinkControllerProvider).activeSession,
          );

  @override
  void initState() {
    super.initState();
    _initial = _identity(widget.session);
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) unawaited(_show());
    });
  }

  void _slider(Object? id, Object? raw) {
    if (!_valid || id is! String || raw is! num || !raw.isFinite) return;
    final slider = widget.tree.sliders[id];
    if (slider == null) return;
    final value = raw.clamp(slider.min, slider.max).roundToDouble();
    if (_sentSliderValues[id] == value) return;
    _sentSliderValues[id] = value;
    slider.change(value);
  }

  Future<void> _show() async {
    _owner = _token;
    _tracking = true;
    _menuChannel.setMethodCallHandler((call) async {
      if (call.method == 'slider' && call.arguments is Map) {
        final args = call.arguments as Map;
        if (args['token'] == _token) _slider(args['id'], args['value']);
      }
    });
    final anchor = widget.anchor;
    var unavailable = false;
    try {
      final answer = await _menuChannel
          .invokeMapMethod<String, dynamic>('show', {
            'token': _token,
            'viewId': widget.viewId,
            'dark': widget.dark,
            'opacity': widget.opacity,
            'x': anchor.right,
            'top': anchor.top,
            'bottom': anchor.bottom,
            'fromBall': widget.fromBall,
            'items': widget.tree.rows,
          });
      if (!_valid || answer?['token'] != _token) return;
      // Some OS releases defer Flutter callbacks until the tracking loop
      // unwinds. Do not lose the final drag or replay an already sent value.
      if (answer?['values'] case final Map values) {
        values.forEach(_slider);
      }
      final id = answer?['selected'];
      if (_valid && id is String) widget.tree.actions[id]?.call();
    } on MissingPluginException {
      unavailable = true;
    } on PlatformException {
      unavailable = true;
    } finally {
      final active = _tracking && _owner == _token;
      _detach();
      if (mounted && active) {
        if (unavailable) {
          widget.onUnavailable();
        } else {
          widget.onDismiss();
        }
      }
    }
  }

  @override
  void didUpdateWidget(_MacControlPopup oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (_initial != _identity(widget.session) ||
        oldWidget.viewId != widget.viewId) {
      _cancel();
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted) widget.onDismiss();
      });
    } else if (_tracking) {
      final updates = <String, List<_MacRow>>{};
      for (final entry in widget.tree.modeMenus.entries) {
        final old = oldWidget.tree.modeMenus[entry.key];
        final rows = entry.value;
        if (old == null ||
            old.length != rows.length ||
            rows.asMap().entries.any((r) => !mapEquals(old[r.key], r.value))) {
          updates[entry.key] = rows;
        }
      }
      if (updates.isNotEmpty || oldWidget.opacity != widget.opacity) {
        unawaited(
          _notify('update', {
            if (updates.isNotEmpty) 'modes': updates,
            'opacity': widget.opacity,
          }),
        );
      }
    }
  }

  Future<void> _notify(
    String method, [
    Map<String, Object?> args = const {},
  ]) async {
    try {
      await _menuChannel.invokeMethod<void>(method, {'token': _token, ...args});
    } on MissingPluginException {
      // The host can already have detached the session window.
    } on PlatformException {
      // Ignore a late update during shutdown.
    }
  }

  void _detach() {
    _tracking = false;
    if (_owner == _token) {
      _owner = null;
      _menuChannel.setMethodCallHandler(null);
    }
  }

  void _cancel() {
    if (_tracking) unawaited(_notify('cancel'));
    _detach();
  }

  @override
  void dispose() {
    _cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) =>
      const AbsorbPointer(child: SizedBox.expand());
}

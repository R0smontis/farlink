import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import 'home_toolbar_actions.dart';
import 'status_detail_popover.dart';

const _viewType = 'cn.farlink.app/home-toolbar';

class MacHomeToolbar extends DesktopHomeToolbar {
  const MacHomeToolbar({
    super.key,
    required super.onAccount,
    super.onDeviceInfo,
    super.onShowUpdates,
  });

  @override
  ConsumerState<MacHomeToolbar> createState() => _MacHomeToolbarState();
}

class _MacHomeToolbarState extends DesktopHomeToolbarState<MacHomeToolbar> {
  final _status = ShadPopoverController();

  @override
  void showStatus() => _status.show();

  @override
  void hideStatus() => _status.hide();

  Future<void> _action(MethodCall call) => dispatch(call.method, call.arguments);

  @override
  void dispose() {
    _status.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final summary = ref.watch(homeToolbarSummary);
    final mobiles = ref.watch(homeToolbarMobiles);
    final pending = summary.pendingDisplays.split(',').toSet();
    final active = summary.activeDisplays.split(',').toSet();
    return ShadPopover(
      controller: _status,
      anchor: const ShadAnchorAuto(offset: Offset(0, 8)),
      popover: (_) => StatusDetailPopover(
        onClose: _status.hide,
        onOpenNetworkSettings: () =>
            ref.read(farlinkControllerProvider.notifier).openSettings(tab: 3),
      ),
      child: SizedBox(
        width: 168,
        height: 36,
        child: _ToolbarView(
          onAction: _action,
          data: {
            'dark': ShadTheme.of(context).brightness == Brightness.dark,
            'enabled': ModalRoute.isCurrentOf(context) != false,
            'signedIn': summary.signedIn,
            'username': summary.username,
            'busy': summary.busy,
            'count': summary.count,
            'version': summary.version,
            'accountError': summary.accountError,
            'accountTls': summary.accountTls,
            'permissions': summary.permissionIssue,
            'signalIssue': summary.signalIssue,
            'canCheck': summary.canCheck,
            'update': summary.update,
            'incoming': summary.incoming,
            'mobiles': [
              for (final d in mobiles)
                {
                  'id': d.id,
                  'name': d.displayName.isEmpty ? d.id : d.displayName,
                  'online': d.online || active.contains(d.id),
                  'pending': pending.contains(d.id),
                  'active': active.contains(d.id),
                  'ios': d.platform == 'ios',
                },
            ],
          },
        ),
      ),
    );
  }
}

// Keep the same NSButtons and popover anchors during account/presence changes.
// Each platform view owns its channel, even across preview hot restarts.
class _ToolbarView extends StatefulWidget {
  const _ToolbarView({required this.data, required this.onAction});
  final Map<String, Object?> data;
  final Future<void> Function(MethodCall) onAction;

  @override
  State<_ToolbarView> createState() => _ToolbarViewState();
}

class _ToolbarViewState extends State<_ToolbarView> {
  MethodChannel? _channel;

  void _created(int id) {
    if (!mounted) return;
    final channel = _channel = OptionalMethodChannel('$_viewType/$id');
    channel.setMethodCallHandler((call) => widget.onAction(call));
    // State may have changed while AppKit was creating the view.
    unawaited(channel.invokeMethod<void>('update', widget.data));
  }

  @override
  void didUpdateWidget(_ToolbarView oldWidget) {
    super.didUpdateWidget(oldWidget);
    unawaited(_channel?.invokeMethod<void>('update', widget.data));
  }

  @override
  void dispose() {
    _channel?.setMethodCallHandler(null);
    unawaited(_channel?.invokeMethod<void>('dispose'));
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => AppKitView(
    viewType: _viewType,
    creationParams: widget.data,
    creationParamsCodec: const StandardMessageCodec(),
    onPlatformViewCreated: _created,
  );
}

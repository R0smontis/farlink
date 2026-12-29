import 'package:cupertino_ui/cupertino_ui.dart' as cupertino;
import 'package:flutter/foundation.dart' show listEquals, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/control_activity.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/device_confirmation.dart';
import '../widgets/device_platform_icon.dart';
import '../widgets/home_icon.dart';
import '../widgets/windows_home_svg.dart';
import 'session_elapsed.dart';
import 'windows_home_layout.dart';

typedef _Viewer = ({
  String name,
  String platform,
  String? handle,
  int seconds,
  bool watch,
  bool sameAccount,
  bool canEnd,
});

/// The window is authoritative for this machine, including direct sessions.
/// Other viewers are only learned from a live report for the selected host.
class _ControlList {
  const _ControlList(this.report, this.rows);
  final ControlActivity? report;
  final List<_Viewer> rows;
  bool get mine => rows.isNotEmpty && rows.first.handle == null;

  static _ControlList read(FarlinkAppState state, DeviceEntry device) {
    final window = state.windowForDevice(device);
    final current = window?.isConnected == true;
    final report = state.activityFor(device);
    if (!current && report == null) return const _ControlList(null, []);
    final local = state.snapshot.local;
    final roster = state.snapshot.account.devices;
    AccountDeviceEntry? profile(String id) =>
        id.isEmpty ? null : roster.where((d) => d.deviceId == id).firstOrNull;
    final rows = <_Viewer>[];
    if (current) {
      final self = profile(local.deviceId);
      final name = [self?.alias, local.hostName, self?.name]
          .whereType<String>()
          .map((s) => s.trim())
          .where((s) => s.isNotEmpty)
          .firstOrNull;
      rows.add((
        name: name ?? '本机',
        platform: local.platform.isNotEmpty && local.platform != 'unknown'
            ? local.platform
            : self?.platform ?? '',
        handle: null,
        seconds: window!.elapsedSeconds ?? 0,
        watch: window.watchOnly || window.viewOnlyLocked,
        sameAccount: true,
        canEnd: true,
      ));
    }
    if (report != null) {
      for (final peer in report.viewers) {
        if (peer.pending || peer.deviceId == local.deviceId) continue;
        final account = profile(peer.deviceId);
        final name = account == null
            ? '其他设备'
            : account.alias.isNotEmpty
            ? account.alias
            : account.name.isNotEmpty
            ? account.name
            : account.deviceId;
        rows.add((
          name: name,
          platform: account?.platform ?? '',
          handle: peer.handle,
          seconds: report.elapsed(peer),
          watch: peer.watchOnly,
          sameAccount: account != null,
          canEnd: peer.canDisconnect && report.canManage,
        ));
      }
    }
    return _ControlList(report, rows);
  }

  @override
  bool operator ==(Object other) =>
      other is _ControlList &&
      other.report == report &&
      listEquals(other.rows, rows);
  @override
  int get hashCode => Object.hash(report, Object.hashAll(rows));
}

class ControlledBadge extends ConsumerWidget {
  const ControlledBadge(this.device, {super.key, this.mobile = false});
  final DeviceEntry device;
  final bool mobile;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final count = ref.watch(
      farlinkControllerProvider.select((s) {
        if (device.id.isNotEmpty && device.id == s.snapshot.local.deviceId) {
          return s.snapshot.incomingSessions.where((r) => !r.dataOnly).length;
        }
        return _ControlList.read(s, device).rows.length;
      }),
    );
    if (count == 0) return const SizedBox.shrink();
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final color = dark ? const Color(0xff91beff) : const Color(0xff4783f5);
    final windows = WindowsHome.enabled;
    final badge = Container(
      key: const ValueKey('control-count-badge'),
      height: mobile ? 20 : 16,
      constraints: BoxConstraints(minWidth: windows ? 26 : 32),
      padding: EdgeInsets.symmetric(horizontal: windows ? 3 : 4),
      alignment: Alignment.center,
      decoration: BoxDecoration(
        border: Border.all(color: color),
        borderRadius: BorderRadius.circular(mobile ? 4 : 5),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        mainAxisAlignment: MainAxisAlignment.center,
        spacing: 3,
        children: [
          HomeIcon(
            HomeGlyph.controlCount,
            color: color,
            size: mobile ? 12 : 10,
          ),
          FittedBox(
            fit: BoxFit.scaleDown,
            child: Text(
              '$count',
              style: TextStyle(
                fontSize: mobile ? 12 : 11,
                height: 1.15,
                fontWeight: FontWeight.w500,
                color: color,
              ),
            ),
          ),
        ],
      ),
    );
    return Padding(
      padding: EdgeInsets.only(left: mobile ? 5 : 4),
      child: Semantics(
        label: '被控中 $count',
        excludeSemantics: true,
        child: Center(
          widthFactor: 1,
          heightFactor: 1,
          child: windows && count == 1 && !dark
              ? WindowsHomeSvg(
                  'controlled_cnt_1',
                  width: 26,
                  height: 16,
                  fallback: badge,
                )
              : badge,
        ),
      ),
    );
  }
}

Future<bool> _confirm(
  BuildContext context,
  String title,
  String message,
  String action,
) async {
  if (defaultTargetPlatform == TargetPlatform.iOS) {
    return await cupertino.showCupertinoDialog<bool>(
          context: context,
          builder: (dialog) => cupertino.CupertinoAlertDialog(
            title: Text(title),
            content: Text(message),
            actions: [
              cupertino.CupertinoDialogAction(
                isDefaultAction: true,
                onPressed: () => Navigator.of(dialog).pop(false),
                child: const Text('取消'),
              ),
              cupertino.CupertinoDialogAction(
                isDestructiveAction: true,
                onPressed: () => Navigator.of(dialog).pop(true),
                child: Text(action),
              ),
            ],
          ),
        ) ==
        true;
  }
  if (defaultTargetPlatform == TargetPlatform.android) {
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final blue = dark ? tokens.brandBlue : const Color(0xff407cff);
    return await showGeneralDialog<bool>(
          context: context,
          barrierDismissible: true,
          barrierLabel: '取消',
          barrierColor: const Color(0x73000000),
          transitionDuration: MediaQuery.disableAnimationsOf(context)
              ? Duration.zero
              : const Duration(milliseconds: 160),
          pageBuilder: (dialog, _, _) {
            Widget button(String label, bool confirmed) => ShadButton(
              onPressed: () => Navigator.of(dialog).pop(confirmed),
              backgroundColor: confirmed
                  ? blue
                  : dark
                  ? tokens.softButtonBg
                  : const Color(0xffdef1ff),
              foregroundColor: confirmed ? const Color(0xffffffff) : blue,
              pressedBackgroundColor: confirmed
                  ? const Color(0xff2462df)
                  : blue.withValues(alpha: .22),
              height: 40,
              shadows: const [],
              decoration: ShadDecoration(
                border: ShadBorder.all(
                  width: 0,
                  radius: BorderRadius.circular(10),
                ),
              ),
              child: Text(
                label,
                style: const TextStyle(
                  fontSize: 16,
                  fontWeight: FontWeight.w500,
                ),
              ),
            );
            return SafeArea(
              child: Center(
                child: SingleChildScrollView(
                  padding: const EdgeInsets.all(24),
                  child: Semantics(
                    namesRoute: true,
                    label: title,
                    child: Container(
                      width: 288,
                      padding: const EdgeInsets.fromLTRB(20, 24, 20, 20),
                      decoration: BoxDecoration(
                        color: dark ? tokens.cardBg : const Color(0xffffffff),
                        borderRadius: BorderRadius.circular(10),
                      ),
                      child: Column(
                        mainAxisSize: MainAxisSize.min,
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          Text(
                            message,
                            style: TextStyle(
                              fontSize: 15,
                              height: 1.5,
                              color: tokens.textSecondary,
                              decoration: TextDecoration.none,
                              fontWeight: FontWeight.w400,
                            ),
                          ),
                          const SizedBox(height: 16),
                          button(action, true),
                          const SizedBox(height: 16),
                          button('取消', false),
                        ],
                      ),
                    ),
                  ),
                ),
              ),
            );
          },
        ) ==
        true;
  }
  return showDeviceConfirmation(
    context: context,
    title: title,
    message: message,
    confirmLabel: action,
    fallback: (dialog) => ShadDialog.alert(
      title: Text(title, style: const TextStyle(fontSize: 16)),
      description: Text(message),
      actions: [
        ShadButton.outline(
          onPressed: () => Navigator.pop(dialog, false),
          child: const Text('取消'),
        ),
        ShadButton(
          onPressed: () => Navigator.pop(dialog, true),
          child: Text(action),
        ),
      ],
    ),
  );
}

Future<bool> confirmDeviceTakeover(BuildContext context) =>
    _confirm(context, '接管当前设备', '当前设备正在被控中，接管设备后可进行远控。', '接管设备');

class DeviceControlPanel extends ConsumerWidget {
  const DeviceControlPanel({
    super.key,
    required this.device,
    this.mobile = false,
  });
  final DeviceEntry device;
  final bool mobile;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final list = ref.watch(
      farlinkControllerProvider.select((s) => _ControlList.read(s, device)),
    );
    if (list.rows.isEmpty) return const SizedBox.shrink();
    return _Panel(
      key: ValueKey(device.id),
      list: list,
      device: device,
      mobile: mobile,
    );
  }
}

class _Panel extends ConsumerStatefulWidget {
  const _Panel({
    super.key,
    required this.list,
    required this.device,
    required this.mobile,
  });
  final _ControlList list;
  final DeviceEntry device;
  final bool mobile;

  @override
  ConsumerState<_Panel> createState() => _PanelState();
}

class _PanelState extends ConsumerState<_Panel> {
  bool _expanded = false, _hovered = false, _focused = false, _busy = false;

  (int?, String, int?)? _localWindow() {
    final state = ref.read(farlinkControllerProvider);
    final row = state.windowForDevice(widget.device);
    if (row == null || !row.isConnected) return null;
    return (state.sessionViewId, row.remoteId, row.media.binding);
  }

  Future<void> _end(_ControlList source, List<_Viewer> targets) async {
    if (_busy || targets.isEmpty || targets.any((v) => !v.canEnd)) return;
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final handles = {
      for (final v in targets)
        if (v.handle case final id?) id,
    };
    if (handles.isEmpty) {
      await ctrl.showSessionWindow(widget.device, disconnect: true);
      return;
    }
    final report = source.report;
    if (report == null) return;
    final includesLocal = targets.any((v) => v.handle == null);
    final window = includesLocal ? _localWindow() : null;
    if (includesLocal && window == null) return;
    setState(() => _busy = true);
    try {
      final message = targets.length == 1
          ? '断开与 ${targets.first.name} 的连接？'
          : '断开这 ${targets.length} 个连接？';
      if (!await _confirm(context, '断开远控', message, '确认断开') || !mounted) return;
      if (includesLocal && window != _localWindow()) {
        ctrl.emitToast('远控连接已变更', isError: true);
        return;
      }
      final ended = await ctrl.endDeviceControls(report, handles);
      if (ended && mounted && includesLocal && window == _localWindow()) {
        await ctrl.showSessionWindow(widget.device, disconnect: true);
      }
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final list = widget.list;
    final mobile = widget.mobile;
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final ink = dark ? const Color(0xff9dcaff) : const Color(0xff1466ce);
    final count = list.rows.length;
    final allAccount = list.rows.every((v) => v.sameAccount);
    final action = list.rows.every((v) => v.watch)
        ? '正在观看'
        : list.rows.any((v) => v.watch)
        ? '已连接'
        : '正在控制';
    final summary = list.mine && count == 1
        ? '本机$action此电脑'
        : '当前有 $count 台${allAccount && !mobile ? "本账号" : ""}设备$action此电脑';
    final tokens = FarlinkTokens.of(context);
    final corner = Radius.circular(mobile ? 8 : 5);
    final radius = BorderRadius.all(corner);
    final outline = dark ? const Color(0xff415c7d) : const Color(0xffc4e5ff);
    final enabled = !_busy && list.rows.every((v) => v.canEnd);
    final endAll = _EndButton(
      label: '断开所有远控',
      primary: true,
      mobile: mobile,
      action: enabled ? () => _end(list, list.rows) : null,
    );
    final title = Row(
      mainAxisSize: MainAxisSize.min,
      spacing: 8,
      children: [
        if (mobile)
          Image.asset(
            HomeGlyph.session.assetPath!,
            width: 20,
            height: 20,
            color: ink,
            excludeFromSemantics: true,
          )
        else
          HomeIcon(
            HomeGlyph.session,
            windowsAsset: 'controlled_icon',
            color: ink,
            size: 20,
          ),
        Text(
          '被控中',
          style: TextStyle(
            fontSize: mobile ? 18 : 16,
            height: 1.25,
            fontWeight: FontWeight.w600,
            color: ink,
          ),
        ),
      ],
    );
    final chevron = RotatedBox(
      quarterTurns: _expanded ? 2 : 0,
      child: HomeIcon(
        HomeGlyph.controlArrow,
        size: mobile ? 18 : 24,
        color: ink,
      ),
    );
    void toggle() => setState(() => _expanded = !_expanded);
    return Padding(
      padding: const EdgeInsets.only(bottom: 16),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          FocusableActionDetector(
            mouseCursor: SystemMouseCursors.basic,
            onShowFocusHighlight: (value) => setState(() => _focused = value),
            onShowHoverHighlight: mobile
                ? null
                : (value) => setState(() => _hovered = value),
            actions: {
              ActivateIntent: CallbackAction<ActivateIntent>(
                onInvoke: (_) {
                  toggle();
                  return null;
                },
              ),
            },
            child: Semantics(
              expanded: _expanded,
              container: true,
              explicitChildNodes: true,
              child: GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: toggle,
                child: Container(
                  key: const ValueKey('device-control-bar'),
                  constraints: const BoxConstraints(minHeight: 56),
                  decoration: BoxDecoration(
                    color: dark
                        ? const Color(0xff193555)
                        : mobile
                        ? const Color(0xffbbdfff)
                        : const Color(0xffdff1ff),
                    borderRadius: _expanded
                        ? BorderRadius.vertical(top: corner)
                        : radius,
                    image: dark
                        ? null
                        : DecorationImage(
                            image: AssetImage(
                              HomeGlyph.controlBanner.assetPath!,
                            ),
                            fit: BoxFit.fill,
                          ),
                  ),
                  foregroundDecoration: BoxDecoration(
                    borderRadius: _expanded
                        ? BorderRadius.vertical(top: corner)
                        : radius,
                    border: Border.all(
                      color: _hovered || _focused
                          ? const Color(0xff518afb)
                          : mobile
                          ? const Color(0x00000000)
                          : outline,
                      width: _hovered || _focused ? 2 : 1,
                    ),
                  ),
                  padding: EdgeInsets.fromLTRB(
                    16,
                    mobile ? 10 : 8,
                    16,
                    mobile ? 9 : 8,
                  ),
                  child: LayoutBuilder(
                    builder: (context, c) {
                      final compact =
                          mobile ||
                          c.maxWidth < 405 ||
                          MediaQuery.textScalerOf(context).scale(13) > 16;
                      final caption = Text(
                        summary,
                        style: TextStyle(
                          color: ink,
                          fontSize: mobile ? 12 : 13,
                          height: 1.4,
                          fontWeight: FontWeight.w500,
                        ),
                        maxLines: compact ? 2 : 1,
                        overflow: TextOverflow.ellipsis,
                      );
                      final arrow = Semantics(
                        label: _expanded ? '收起会话' : '展开会话',
                        button: true,
                        onTap: toggle,
                        child: chevron,
                      );
                      if (compact) {
                        return Column(
                          mainAxisSize: MainAxisSize.min,
                          children: [
                            Row(
                              children: [
                                Expanded(
                                  child: Align(
                                    alignment: Alignment.centerLeft,
                                    child: FittedBox(
                                      fit: BoxFit.scaleDown,
                                      child: title,
                                    ),
                                  ),
                                ),
                                endAll,
                              ],
                            ),
                            Container(
                              height: 1,
                              color: ink.withValues(alpha: .21),
                              margin: const EdgeInsets.only(top: 8, bottom: 7),
                            ),
                            Row(
                              children: [
                                Expanded(child: caption),
                                arrow,
                              ],
                            ),
                          ],
                        );
                      }
                      return Row(
                        children: [
                          title,
                          Container(
                            width: 1,
                            height: 16,
                            color: ink.withValues(alpha: .09),
                            margin: const EdgeInsets.symmetric(horizontal: 12),
                          ),
                          Expanded(child: caption),
                          const SizedBox(width: 6),
                          endAll,
                          const SizedBox(width: 4),
                          arrow,
                        ],
                      );
                    },
                  ),
                ),
              ),
            ),
          ),
          AnimatedSize(
            duration: MediaQuery.disableAnimationsOf(context)
                ? Duration.zero
                : const Duration(milliseconds: 170),
            alignment: Alignment.topCenter,
            curve: Curves.easeOutCubic,
            child: !_expanded
                ? const SizedBox(width: double.infinity)
                : Container(
                    key: const ValueKey('device-control-details'),
                    padding: EdgeInsets.fromLTRB(
                      16,
                      mobile ? 8 : 10,
                      16,
                      mobile ? 12 : 14,
                    ),
                    decoration: BoxDecoration(
                      color: mobile && !dark ? const Color(0xffffffff) : null,
                      gradient: mobile && !dark
                          ? null
                          : LinearGradient(
                              begin: Alignment.topCenter,
                              end: Alignment.bottomCenter,
                              colors: [
                                dark
                                    ? const Color(0xff203247)
                                    : const Color(0xfff0f9ff),
                                tokens.cardBg,
                              ],
                              stops: const [0, .6],
                            ),
                      border: mobile ? null : Border.all(color: tokens.border),
                      borderRadius: BorderRadius.vertical(bottom: corner),
                    ),
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.stretch,
                      children: [
                        for (final own in [true, false])
                          if (list.rows.any((v) => v.sameAccount == own)) ...[
                            if (!own && list.rows.any((v) => v.sameAccount))
                              const SizedBox(height: 14),
                            Text(
                              own ? '本账号设备' : '其他设备',
                              style: TextStyle(
                                color: tokens.textSecondary,
                                fontSize: mobile ? 11 : 13,
                                height: 1.4,
                              ),
                            ),
                            for (final v in list.rows.where(
                              (v) => v.sameAccount == own,
                            ))
                              Padding(
                                key: ValueKey(v.handle ?? 'current-controller'),
                                padding: const EdgeInsets.only(top: 12),
                                child: _ControlRow(
                                  viewer: v,
                                  mobile: mobile,
                                  action: v.canEnd && !_busy
                                      ? () => _end(list, [v])
                                      : null,
                                ),
                              ),
                          ],
                      ],
                    ),
                  ),
          ),
        ],
      ),
    );
  }
}

class _ControlRow extends StatelessWidget {
  const _ControlRow({
    required this.viewer,
    required this.mobile,
    required this.action,
  });
  final _Viewer viewer;
  final bool mobile;
  final VoidCallback? action;

  @override
  Widget build(BuildContext context) {
    final v = viewer;
    final tokens = FarlinkTokens.of(context);
    final platform = DevicePlatformIcon.normalizePlatform(v.platform);
    final glyph = switch (platform) {
      'windows' => HomeGlyph.controllerWindows,
      'macos' => HomeGlyph.controllerMac,
      'linux' => HomeGlyph.controllerLinux,
      'android' => HomeGlyph.controllerAndroid,
      'ios' => HomeGlyph.controllerPhone,
      'tv' || 'androidtv' => HomeGlyph.controllerTV,
      _ => null,
    };
    final size = mobile ? 32.0 : 40.0;
    final icon = WindowsHome.enabled
        ? HomeIcon.platformGlyph(platform, online: true, size: size)
        : glyph;
    final hint = TextStyle(
      fontSize: mobile ? 10 : 11.5,
      height: 1.35,
      color: tokens.textSecondary,
    );
    return Row(
      children: [
        if (icon != null)
          HomeIcon(icon, size: size)
        else
          SizedBox.square(
            dimension: size,
            child: Center(
              child: HomeIcon(
                HomeGlyph.session,
                color: tokens.brandBlue,
                size: 24,
                windowsAsset: 'controlled_other',
              ),
            ),
          ),
        const SizedBox(width: 10),
        Expanded(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            mainAxisSize: MainAxisSize.min,
            children: [
              Row(
                children: [
                  Flexible(
                    child: Text(
                      v.name,
                      style: TextStyle(
                        color: tokens.textPrimary,
                        fontSize: 14,
                        height: 1.35,
                      ),
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                    ),
                  ),
                  if (v.handle == null && v.name != '本机') ...[
                    const SizedBox(width: 4),
                    DecoratedBox(
                      decoration: BoxDecoration(
                        color: tokens.brandBlue.withValues(alpha: .12),
                        borderRadius: BorderRadius.circular(3),
                      ),
                      child: Padding(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 3,
                          vertical: 1,
                        ),
                        child: Text(
                          '本机',
                          style: TextStyle(
                            fontSize: 10,
                            color: tokens.brandBlue,
                            height: 1.3,
                          ),
                        ),
                      ),
                    ),
                  ],
                ],
              ),
              const SizedBox(height: 2),
              FittedBox(
                fit: BoxFit.scaleDown,
                alignment: Alignment.centerLeft,
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Text(v.watch ? '观看模式' : '远程控制', style: hint),
                    Container(
                      height: 11,
                      width: 1,
                      color: tokens.separator,
                      margin: const EdgeInsets.symmetric(horizontal: 5),
                    ),
                    Text('连接时长 ', style: hint),
                    SessionElapsed(v.seconds, style: hint),
                  ],
                ),
              ),
            ],
          ),
        ),
        const SizedBox(width: 6),
        _EndButton(
          label: '断开远控',
          primary: false,
          mobile: mobile,
          action: action,
        ),
      ],
    );
  }
}

class _EndButton extends StatelessWidget {
  const _EndButton({
    required this.label,
    required this.action,
    required this.primary,
    required this.mobile,
  });
  final String label;
  final VoidCallback? action;
  final bool primary, mobile;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final blue = tokens.brandBlue;
    final base = mobile || primary
        ? (dark ? tokens.cardBg : const Color(0xffffffff))
        : dark
        ? tokens.separator
        : const Color(0xffededed);
    final control = ShadButton(
      cursor: SystemMouseCursors.basic,
      height: mobile ? 26 : 22,
      width: mobile ? (primary ? 96 : 74) : (primary ? 92 : 66),
      padding: EdgeInsets.zero,
      shadows: const [],
      backgroundColor: base,
      hoverBackgroundColor: Color.alphaBlend(blue.withValues(alpha: .09), base),
      pressedBackgroundColor: Color.alphaBlend(
        blue.withValues(alpha: .2),
        base,
      ),
      foregroundColor: mobile ? blue : tokens.textPrimary,
      hoverForegroundColor: mobile ? blue : tokens.textPrimary,
      decoration: ShadDecoration(
        border: ShadBorder.all(
          width: mobile ? 1 : 0,
          color: mobile ? blue : const Color(0x00000000),
          radius: BorderRadius.circular(mobile ? 4 : 6),
        ),
      ),
      enabled: action != null,
      onPressed: action,
      child: FittedBox(
        fit: BoxFit.scaleDown,
        child: Text(
          label,
          style: TextStyle(
            fontSize: mobile ? 12 : 13,
            height: 1.35,
            fontWeight: FontWeight.w400,
          ),
        ),
      ),
    );
    return action != null
        ? control
        : ShadTooltip(
            builder: (_) => const Text('需双方设备开启同账号互信'),
            child: control,
          );
  }
}

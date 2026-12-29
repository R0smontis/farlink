import 'dart:async';
import 'dart:math' as math;

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:url_launcher/url_launcher.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import '../widgets/home_spinner.dart';
import '../widgets/windows_fluent.dart';
import '../widgets/windows_home_svg.dart';
import 'home_toolbar_actions.dart';
import 'status_detail_popover.dart';

enum _Tool {
  display('无线副屏', 'second_screen', LucideIcons.panelsTopLeft),
  history('连接记录', 'message_center', LucideIcons.bell),
  account('账户', 'header', LucideIcons.userRound),
  more('更多', 'help', LucideIcons.menu);

  const _Tool(this.label, this.asset, this.icon);
  final String label;
  final String asset;
  final IconData icon;
}

enum _Panel {
  displays(_Tool.display, 284),
  account(_Tool.account, 240),
  menu(_Tool.more, 200),
  help(_Tool.more, 200),
  status(_Tool.more, 320);

  const _Panel(this.tool, this.width);
  final _Tool tool;
  final double width;
}

class WindowsHomeToolbar extends DesktopHomeToolbar {
  const WindowsHomeToolbar({
    super.key,
    required super.onAccount,
    super.onShowUpdates,
    super.onDeviceInfo,
  });

  @override
  ConsumerState<WindowsHomeToolbar> createState() => _WindowsHomeToolbarState();
}

class _WindowsHomeToolbarState
    extends DesktopHomeToolbarState<WindowsHomeToolbar>
    with WindowListener {
  final _portal = OverlayPortalController();
  _Panel? _panel;
  static const _buttonSize = 48.0;

  @override
  void initState() {
    super.initState();
    windowManager.addListener(this);
  }

  @override
  void dispose() {
    windowManager.removeListener(this);
    super.dispose();
  }

  @override
  void onWindowBlur() => _dismiss();

  void _dismiss() {
    if (!mounted || _panel == null) return;
    _portal.hide();
    setState(() => _panel = null);
  }

  void _open(_Panel panel) {
    setState(() => _panel = panel);
    _portal.show();
  }

  @override
  void showStatus() => _open(_Panel.status);

  @override
  void hideStatus() {
    if (_panel == _Panel.status) _dismiss();
  }

  void _select(_Tool tool) {
    if (ref.read(farlinkControllerProvider).appLocked) return;
    unawaited(dispatch('activity'));
    if (_panel?.tool == tool) {
      _dismiss();
      return;
    }
    switch (tool) {
      case _Tool.display:
        _open(_Panel.displays);
      case _Tool.history:
        _run('history');
      case _Tool.account:
        _open(_Panel.account);
      case _Tool.more:
        _open(_Panel.menu);
    }
  }

  void _run(String name, [Object? argument]) {
    if (name == 'help') {
      _open(_Panel.help);
      return;
    }
    if (!const {
      'status',
      'sync',
      'displayStart',
      'displayStop',
    }.contains(name)) {
      _dismiss();
    }
    unawaited(dispatch(name, argument));
  }

  Future<void> _external(String url) async {
    _dismiss();
    if (ref.read(farlinkControllerProvider).appLocked) return;
    try {
      if (await launchUrl(
        Uri.parse(url),
        mode: LaunchMode.externalApplication,
      )) {
        return;
      }
    } on Exception {
      // ms-settings may be unavailable on a managed Windows installation.
    }
    if (mounted) {
      ref
          .read(farlinkControllerProvider.notifier)
          .emitToast(
            url.startsWith('ms-settings:') ? '请在系统设置中打开「显示器」' : '无法打开链接',
            isError: true,
          );
    }
  }

  @override
  Widget build(BuildContext context) {
    ref.listen(farlinkControllerProvider.select((s) => s.appLocked), (
      _,
      locked,
    ) {
      if (locked) _dismiss();
    });
    final summary = ref.watch(homeToolbarSummary);
    final tokens = FarlinkTokens.of(context);
    final panel = _panel;
    return OverlayPortal.overlayChildLayoutBuilder(
      controller: _portal,
      overlayChildBuilder: (context, info) {
        if (panel == null) return const SizedBox.shrink();
        final anchor = MatrixUtils.transformRect(
          info.childPaintTransform,
          Offset.zero & info.childSize,
        );
        final size = info.overlaySize;
        final width = math.min(panel.width, size.width);
        final center = anchor.left + (panel.tool.index + .5) * _buttonSize;
        final left = (center - width / 2).clamp(0.0, size.width - width);
        final body = switch (panel) {
          _Panel.displays => _Displays(
            run: _run,
            onLayout: () => _external('ms-settings:display'),
          ),
          _Panel.account => _AccountPanel(run: _run),
          _Panel.menu => _MoreMenu(run: _run),
          _Panel.help => _HelpPanel(open: _external),
          _Panel.status => StatusDetailPopover(
            key: const ValueKey('windows-service-status'),
            onClose: _dismiss,
            onOpenNetworkSettings: () => _run('network'),
          ),
        };
        return Positioned(
          top: anchor.bottom,
          left: left,
          width: width,
          child: TapRegion(
            groupId: _portal,
            onTapOutside: (_) => _dismiss(),
            child: CallbackShortcuts(
              bindings: {
                const SingleActivator(LogicalKeyboardKey.escape): _dismiss,
              },
              child: FocusScope(
                autofocus: true,
                child: ConstrainedBox(
                  constraints: BoxConstraints(
                    maxHeight: math.max(0, size.height - anchor.bottom - 8),
                  ),
                  child: WindowsFluent(
                    child: panel == _Panel.status
                        ? SingleChildScrollView(primary: false, child: body)
                        : fluent.FlyoutContent(
                            key: ValueKey('toolbar-panel-${panel.name}'),
                            color: tokens.pillBg,
                            padding: EdgeInsets.zero,
                            shape: RoundedRectangleBorder(
                              borderRadius: BorderRadius.circular(8),
                              side: BorderSide(color: tokens.border),
                            ),
                            child: SingleChildScrollView(
                              primary: false,
                              child: body,
                            ),
                          ),
                  ),
                ),
              ),
            ),
          ),
        );
      },
      child: TapRegion(
        groupId: _portal,
        child: WindowsFluent(
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              for (final tool in _Tool.values)
                _CaptionAction(
                  tool: tool,
                  active: panel?.tool == tool,
                  connected: summary.activeDisplays.isNotEmpty,
                  dot: switch (tool) {
                    _Tool.more when summary.update != null =>
                      tokens.onlineGreen,
                    _Tool.more
                        when summary.signalIssue != null ||
                            summary.permissionIssue =>
                      tokens.warning,
                    _Tool.account when summary.accountError => tokens.danger,
                    _ => null,
                  },
                  onPressed: () => _select(tool),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

// Keep the active display's blue gradients and white detail in dark mode.
// The same ink is also used at low opacity for the embedded hover rectangle.
class _DarkCaptionInk extends ColorMapper {
  const _DarkCaptionInk();

  @override
  Color substitute(
    String? id,
    String elementName,
    String attributeName,
    Color color,
  ) {
    return color == const Color(0xFF000000) ? const Color(0xFFFFFFFF) : color;
  }
}

class _CaptionAction extends StatelessWidget {
  const _CaptionAction({
    required this.tool,
    required this.active,
    required this.connected,
    required this.dot,
    required this.onPressed,
  });
  final _Tool tool;
  final bool active, connected;
  final Color? dot;
  final VoidCallback onPressed;

  @override
  Widget build(BuildContext context) {
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final asset = tool == _Tool.display && connected
        ? 'second_screen_connected'
        : tool.asset;
    return fluent.Tooltip(
      message: tool.label,
      excludeFromSemantics: true,
      child: fluent.HoverButton(
        key: ValueKey('windows-toolbar-${tool.name}'),
        cursor: SystemMouseCursors.basic,
        semanticLabel: tool.label,
        onPressed: onPressed,
        builder: (context, states) {
          final pressed = states.contains(WidgetState.pressed);
          final hover =
              active ||
              states.contains(WidgetState.hovered) ||
              states.contains(WidgetState.focused);
          final variant = pressed
              ? 'clicked'
              : hover
              ? 'hover'
              : 'normal';
          return SizedBox.square(
            dimension: _WindowsHomeToolbarState._buttonSize,
            child: Stack(
              alignment: Alignment.center,
              children: [
                Positioned.fill(
                  child: WindowsHomeSvg(
                    'toolbar_${asset}_$variant',
                    colorMapper: isDark ? const _DarkCaptionInk() : null,
                    fallback: DecoratedBox(
                      decoration: BoxDecoration(
                        color: hover
                            ? FarlinkTokens.of(context).sidebarHoverBg
                            : null,
                        borderRadius: BorderRadius.circular(4),
                      ),
                      child: Icon(tool.icon, size: 16),
                    ),
                  ),
                ),
                if (dot != null)
                  Positioned(right: 10, top: 9, child: _Dot(dot!)),
              ],
            ),
          );
        },
      ),
    );
  }
}

class _Dot extends StatelessWidget {
  const _Dot(this.color);
  final Color color;
  @override
  Widget build(BuildContext context) => Container(
    width: 6,
    height: 6,
    decoration: BoxDecoration(shape: BoxShape.circle, color: color),
  );
}

typedef _Run = void Function(String action, [Object? argument]);

Widget _symbol(
  BuildContext context,
  String name,
  IconData fallback, {
  double size = 18,
}) => SizedBox.square(
  dimension: size,
  child: WindowsHomeSvg(
    'toolbar_$name',
    // The virtual display illustration has several fills and gradients.
    color: name == 'virtual_display'
        ? null
        : FarlinkTokens.of(context).textPrimary,
    fallback: Icon(fallback, size: size - 2),
  ),
);

Widget _divider(BuildContext context) =>
    Container(height: 1, color: FarlinkTokens.of(context).separator);

class _MoreMenu extends ConsumerWidget {
  const _MoreMenu({required this.run});
  final _Run run;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final state = ref.watch(homeToolbarSummary);
    final tokens = FarlinkTokens.of(context);
    Widget item(
      String id,
      String label,
      String? asset,
      IconData fallback, {
      bool enabled = true,
      Color? dot,
    }) {
      return SizedBox(
        height: 32,
        child: fluent.FlyoutListTile(
          key: ValueKey('home-menu-$id'),
          margin: EdgeInsets.zero,
          onPressed: enabled ? () => run(id) : null,
          icon: SizedBox.square(
            dimension: 20,
            child: Center(
              child: asset == null
                  ? Icon(fallback, size: 16, color: tokens.textPrimary)
                  : _symbol(
                      context,
                      asset,
                      fallback,
                      size: id == 'settings' ? 16 : 20,
                    ),
            ),
          ),
          text: Row(
            children: [
              Expanded(
                child: Text(
                  label,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: const TextStyle(fontSize: 14),
                ),
              ),
              if (dot != null) _Dot(dot),
            ],
          ),
        ),
      );
    }

    return Padding(
      padding: const EdgeInsets.all(3),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          item('lock', '安全锁定', 'new_menu_help_safelock', LucideIcons.lock),
          item('settings', '设置', 'icon_setting', LucideIcons.settings),
          item(
            'help',
            '帮助与反馈',
            'new_menu_help_feedback',
            LucideIcons.messageCircleQuestionMark,
          ),
          item(
            'status',
            '服务状态',
            null,
            LucideIcons.server,
            dot: state.signalIssue != null || state.permissionIssue
                ? tokens.warning
                : null,
          ),
          item('about', '关于', 'new_menu_about', LucideIcons.info),
          Padding(
            padding: const EdgeInsets.symmetric(vertical: 3),
            child: _divider(context),
          ),
          item(
            'update',
            '检查更新',
            'new_menu_check_update',
            LucideIcons.circleArrowUp,
            enabled: state.canCheck,
            dot: state.update != null ? tokens.onlineGreen : null,
          ),
        ],
      ),
    );
  }
}

class _HelpPanel extends StatelessWidget {
  const _HelpPanel({required this.open});
  final ValueChanged<String> open;
  @override
  Widget build(BuildContext context) {
    const root = 'https://github.com/R0smontis/farlink';
    return Padding(
      padding: const EdgeInsets.all(3),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          fluent.FlyoutListTile(
            text: const Text('使用指南'),
            onPressed: () => open('$root/blob/main/docs/USER_GUIDE.md'),
          ),
          fluent.FlyoutListTile(
            text: const Text('在 GitHub 上反馈问题'),
            onPressed: () => open('$root/issues'),
          ),
        ],
      ),
    );
  }
}

class _Displays extends ConsumerStatefulWidget {
  const _Displays({required this.run, required this.onLayout});
  final _Run run;
  final VoidCallback onLayout;

  @override
  ConsumerState<_Displays> createState() => _DisplaysState();
}

class _DisplaysState extends ConsumerState<_Displays> {
  bool _expanded = true;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final summary = ref.watch(homeToolbarSummary);
    final devices = ref.watch(homeToolbarMobiles);
    final active = summary.activeDisplays.split(',').toSet();
    final pending = summary.pendingDisplays.split(',').toSet();
    bool available(DeviceEntry d) =>
        d.online || active.contains(d.id) || pending.contains(d.id);
    final online = devices.where(available);
    final offline = devices.where((d) => !available(d));
    final secondary = TextStyle(fontSize: 12, color: tokens.textSecondary);

    Widget device(DeviceEntry d) {
      final live = active.contains(d.id);
      final busy = !live && pending.contains(d.id);
      final action = live
          ? 'displayStop'
          : d.online
          ? 'displayStart'
          : 'device';
      final hint = busy
          ? '正在连接无线副屏'
          : live
          ? '断开无线副屏'
          : d.online
          ? '开启无线副屏'
          : '查看设备详情';
      return Semantics(
        hint: hint,
        child: fluent.FlyoutListTile(
          key: ValueKey('display-device-${d.id}'),
          onPressed: busy ? null : () => widget.run(action, d.id),
          icon: HomeIcon(
            HomeIcon.platformGlyph(
                  d.platform,
                  online: available(d),
                  size: 20,
                ) ??
                HomeGlyph.session,
            size: 20,
          ),
          text: Row(
            children: [
              Expanded(
                child: Text(
                  d.displayName.isEmpty ? d.id : d.displayName,
                  style: TextStyle(fontSize: 14, color: tokens.textPrimary),
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                ),
              ),
              if (busy) ...[
                HomeSpinner(
                  size: 14,
                  color: tokens.textMuted,
                  semanticLabel: null,
                ),
                const SizedBox(width: 4),
                Text('连接中', style: secondary),
              ] else if (live)
                Text('断开', style: secondary.copyWith(color: tokens.brandBlue))
              else if (d.online)
                _symbol(context, 'virtual_display', LucideIcons.monitor),
            ],
          ),
        ),
      );
    }

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Padding(
          padding: const EdgeInsets.fromLTRB(14, 9, 14, 8),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(
                '无线副屏',
                style: TextStyle(
                  fontSize: 13,
                  color: tokens.textPrimary,
                  fontWeight: FontWeight.w600,
                ),
              ),
              const SizedBox(height: 4),
              Text(
                '在同账号的手机或平板上打开 Farlink，选择在线设备即可用作本机的触控副屏。',
                style: secondary.copyWith(height: 1.45),
              ),
            ],
          ),
        ),
        _divider(context),
        Padding(
          padding: const EdgeInsets.only(left: 14, right: 8),
          child: SizedBox(
            height: 36,
            child: Row(
              children: [
                Expanded(child: Text('可连接设备', style: secondary)),
                if (!summary.signedIn)
                  _Link('登录账号', () => widget.run('account'))
                else if (summary.busy)
                  Padding(
                    padding: const EdgeInsets.only(right: 8),
                    child: HomeSpinner(
                      size: 16,
                      color: tokens.textSecondary,
                      semanticLabel: '正在查找设备',
                    ),
                  )
                else
                  fluent.Tooltip(
                    message: '刷新设备',
                    excludeFromSemantics: true,
                    child: fluent.IconButton(
                      key: const ValueKey('display-refresh'),
                      icon: Semantics(
                        label: '刷新设备',
                        child: _symbol(
                          context,
                          'refresh_normal',
                          LucideIcons.refreshCw,
                        ),
                      ),
                      onPressed: () => widget.run('sync'),
                    ),
                  ),
              ],
            ),
          ),
        ),
        if (devices.isEmpty)
          Padding(
            padding: const EdgeInsets.fromLTRB(15, 12, 15, 16),
            child: Text(
              !summary.signedIn
                  ? '登录后可查看同账号的手机和平板'
                  : summary.busy
                  ? '正在查找设备…'
                  : summary.accountError
                  ? '设备同步失败，请重试'
                  : '暂无同账号的手机或平板',
              textAlign: TextAlign.center,
              style: secondary,
            ),
          )
        else ...[
          ...online.map(device),
          if (offline.isNotEmpty) ...[
            _divider(context),
            fluent.FlyoutListTile(
              key: const ValueKey('display-toggle-offline'),
              text: Row(
                children: [
                  Expanded(child: Text('其他设备', style: secondary)),
                  _symbol(
                    context,
                    _expanded ? 'arrow_down' : 'arrow_right',
                    _expanded
                        ? LucideIcons.chevronDown
                        : LucideIcons.chevronRight,
                    size: 14,
                  ),
                ],
              ),
              onPressed: () => setState(() => _expanded = !_expanded),
            ),
            if (_expanded) ...offline.map(device),
          ],
        ],
        _divider(context),
        fluent.FlyoutListTile(
          text: const Text('布局方向', style: TextStyle(fontSize: 14)),
          onPressed: widget.onLayout,
        ),
      ],
    );
  }
}

class _Link extends StatelessWidget {
  const _Link(this.label, this.onPressed);
  final String label;
  final VoidCallback onPressed;
  @override
  Widget build(BuildContext context) => fluent.HoverButton(
    cursor: SystemMouseCursors.basic,
    onPressed: onPressed,
    builder: (context, states) => Padding(
      padding: const EdgeInsets.all(7),
      child: Text(
        label,
        style: TextStyle(
          color: FarlinkTokens.of(context).brandBlue,
          fontSize: 13,
          decoration:
              states.contains(WidgetState.focused) ||
                  states.contains(WidgetState.hovered)
              ? TextDecoration.underline
              : TextDecoration.none,
        ),
      ),
    ),
  );
}

class _AccountPanel extends ConsumerWidget {
  const _AccountPanel({required this.run});
  final _Run run;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final summary = ref.watch(homeToolbarSummary);
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    final user = summary.signedIn;
    final message = !user
        ? '同步设备与快速启动'
        : summary.accountTls
        ? '请核对服务器证书'
        : summary.accountError
        ? '同步失败，请重试'
        : '已绑定 ${summary.count} 台设备';
    return Stack(
      children: [
        Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            const SizedBox(height: 28),
            SizedBox.square(
              dimension: 48,
              child: WindowsHomeSvg(
                'toolbar_avatar_free',
                fallback: Icon(
                  LucideIcons.circleUser,
                  color: tokens.brandBlue,
                  size: 40,
                ),
              ),
            ),
            Padding(
              padding: const EdgeInsets.fromLTRB(16, 10, 16, 12),
              child: Text(
                user ? summary.username : '未登录',
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontSize: 16,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
            ),
            Container(
              margin: const EdgeInsets.symmetric(horizontal: 9),
              padding: const EdgeInsets.symmetric(horizontal: 9, vertical: 7),
              decoration: BoxDecoration(
                borderRadius: BorderRadius.circular(4),
                border: Border.all(color: const Color(0x40AB7733)),
                gradient: LinearGradient(
                  colors: dark
                      ? const [Color(0xFF51422B), Color(0xFF332C23)]
                      : const [Color(0xFFF8E1AF), Color(0xFFFFF4D4)],
                ),
              ),
              child: Row(
                children: [
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          user ? '账号设备' : '登录 Farlink',
                          style: TextStyle(
                            color: tokens.textPrimary,
                            fontWeight: FontWeight.w600,
                            fontSize: 14,
                          ),
                        ),
                        Text(
                          message,
                          style: TextStyle(
                            fontSize: 11,
                            color: tokens.textSecondary,
                          ),
                        ),
                      ],
                    ),
                  ),
                  const SizedBox(width: 4),
                  fluent.Button(
                    onPressed: summary.busy
                        ? null
                        : () => run(
                            !user
                                ? 'account'
                                : summary.accountTls
                                ? 'certificate'
                                : 'sync',
                          ),
                    child: Text(
                      !user
                          ? '登录'
                          : summary.accountTls
                          ? '查看证书'
                          : summary.busy
                          ? '同步中'
                          : '立即同步',
                      style: const TextStyle(fontSize: 12),
                    ),
                  ),
                ],
              ),
            ),
            Padding(
              padding: const EdgeInsets.symmetric(vertical: 5),
              child: Row(
                mainAxisAlignment: MainAxisAlignment.center,
                children: [
                  if (!user || summary.accountError) ...[
                    _Link('服务器设置', () => run('network')),
                    Container(
                      height: 12,
                      width: 1,
                      margin: const EdgeInsets.symmetric(horizontal: 6),
                      color: tokens.separator,
                    ),
                  ],
                  _Link('全部设备', () => run('devices')),
                ],
              ),
            ),
          ],
        ),
        if (user)
          Positioned(
            right: 6,
            top: 6,
            child: fluent.Tooltip(
              message: '退出登录',
              excludeFromSemantics: true,
              child: fluent.IconButton(
                key: const ValueKey('toolbar-account-logout'),
                icon: Semantics(
                  label: '退出登录',
                  child: _symbol(
                    context,
                    'icon_logout',
                    LucideIcons.logOut,
                    size: 28,
                  ),
                ),
                onPressed: summary.busy ? null : () => run('logout'),
              ),
            ),
          ),
      ],
    );
  }
}

// The non-AppKit fallback and Linux retain their existing header geometry.
class DesktopAccountAndHistory extends DesktopHomeToolbar {
  const DesktopAccountAndHistory({
    super.key,
    required super.onAccount,
    super.onShowUpdates,
    required this.builder,
  });

  final Widget Function(VoidCallback openHistory, VoidCallback openAccount)
  builder;

  @override
  ConsumerState<DesktopAccountAndHistory> createState() =>
      _DesktopAccountAndHistoryState();
}

class _DesktopAccountAndHistoryState
    extends DesktopHomeToolbarState<DesktopAccountAndHistory> {
  final _popup = ShadPopoverController();

  @override
  void dispose() {
    _popup.dispose();
    super.dispose();
  }

  @override
  void showStatus() => unawaited(dispatch('network'));
  @override
  void hideStatus() {}

  void _run(String action, [Object? argument]) {
    if (action != 'sync') _popup.hide();
    unawaited(dispatch(action, argument));
  }

  @override
  Widget build(BuildContext context) => ShadPopover(
    controller: _popup,
    anchor: const ShadAnchorAuto(offset: Offset(0, 8)),
    padding: EdgeInsets.zero,
    popover: (_) => WindowsFluent(
      child: SizedBox(width: 240, child: _AccountPanel(run: _run)),
    ),
    child: widget.builder(() => _run('history'), () {
      if (ref.read(farlinkControllerProvider).snapshot.account.signedIn) {
        _popup.toggle();
      } else {
        _run('account');
      }
    }),
  );
}

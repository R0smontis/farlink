import 'dart:async';
import 'dart:io';
import 'dart:math' as math;
import 'dart:ui' show ViewFocusEvent, ViewFocusState;

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/app_access_lock.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/macos_surface.dart';
import '../widgets/home_icon.dart';
import '../widgets/windows_fluent.dart';
import 'home_devices_provider.dart';
import 'about_window.dart';
import 'macos_home_toolbar.dart';
import 'windows_home_toolbar.dart';
import 'status_detail_popover.dart';
import 'windows_home_layout.dart';

bool get _useMacHeader => defaultTargetPlatform == TargetPlatform.macOS;

/// The title, device actions and window controls share one desktop title bar.
class WorkspaceHeader extends ConsumerStatefulWidget {
  const WorkspaceHeader({
    super.key,
    this.onAddFavorite,
    this.onDeviceInfo,
    this.onShowUpdates,
    required this.onOpenAccount,
    required this.onRenameDevice,
    required this.onDeleteDevice,
    this.onEditPreferences,
  });

  final VoidCallback onOpenAccount;
  final ValueChanged<DeviceEntry>? onDeviceInfo;
  final VoidCallback? onAddFavorite;
  final VoidCallback? onShowUpdates;
  final void Function(DeviceEntry device) onRenameDevice;
  final void Function(DeviceEntry device) onDeleteDevice;
  final void Function(DeviceEntry device)? onEditPreferences;

  @override
  ConsumerState<WorkspaceHeader> createState() => _WorkspaceHeaderState();
}

class _WorkspaceHeaderState extends ConsumerState<WorkspaceHeader>
    with WidgetsBindingObserver {
  static const _native = MethodChannel('cn.farlink.app/native');
  final _statusPopoverCtrl = ShadPopoverController();
  final _deviceMoreCtrl = ShadPopoverController();
  bool _menuTracking = false;
  bool? _mainIsKey;
  bool? _nativeToolbar;

  @override
  void initState() {
    super.initState();
    if (_useMacHeader) {
      WidgetsBinding.instance.addObserver(this);
      unawaited(_readInitialFocus());
      unawaited(_probeToolbar());
    }
  }

  Future<void> _probeToolbar() async {
    var supported = false;
    try {
      supported = await _native.invokeMethod<bool>('macHomeToolbarSupported') == true;
    } on MissingPluginException {
      // Older hosts keep the in-window Flutter controls.
    } on PlatformException {
      // The main window may already be closing.
    }
    if (mounted) setState(() => _nativeToolbar = supported);
  }

  // AppKit may have sent its first key-window notification before this
  // header mounted. Never replace a newer view event with the initial reply.
  Future<void> _readInitialFocus() async {
    try {
      final focus = await _native.invokeMethod<bool>('isMainWindowKey');
      if (mounted && _mainIsKey == null && focus != null) {
        setState(() => _mainIsKey = focus);
      }
    } on MissingPluginException {
      // Older runners still forward view focus events.
    } on PlatformException {
      // The main window may already be closing.
    }
  }

  @override
  void didChangeViewFocus(ViewFocusEvent event) {
    if (!mounted || event.viewId != View.of(context).viewId) return;
    final focused = event.state == ViewFocusState.focused;
    if (_mainIsKey != focused) setState(() => _mainIsKey = focused);
  }

  Future<void> _showDeviceMenu(
    BuildContext anchor,
    DeviceEntry device,
    List<_DeviceAction> actions,
  ) async {
    if (_menuTracking) return;
    final box = anchor.findRenderObject() as RenderBox;
    final point = box.localToGlobal(box.size.bottomCenter(Offset.zero));
    final dark = ShadTheme.of(anchor).brightness == Brightness.dark;
    setState(() => _menuTracking = true);
    try {
      final result = await _native.invokeMethod<String>(
        'showDeviceActionMenu',
        {
          'x': point.dx,
          'y': point.dy,
          'dark': dark,
          'items': [
            for (final action in actions)
              {'id': action.id, 'label': action.label, 'symbol': action.symbol},
          ],
        },
      );
      // A cancelled native menu must never open a second (Flutter) popup.
      if (!mounted ||
          result == null ||
          ref.read(homeSelectedDeviceProvider)?.id != device.id ||
          ref.read(farlinkControllerProvider).section !=
              HomeSection.deviceDetail) {
        return;
      }
      actions.where((a) => a.id == result).firstOrNull?.invoke();
    } on MissingPluginException {
      if (mounted) _deviceMoreCtrl.toggle();
    } on PlatformException {
      if (mounted) _deviceMoreCtrl.toggle();
    } finally {
      if (mounted) setState(() => _menuTracking = false);
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _statusPopoverCtrl.dispose();
    _deviceMoreCtrl.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(
      farlinkControllerProvider.select(
        (value) => (
          section: value.section,
          signalConnected: value.snapshot.local.signalConnected,
          signalTlsError: value.snapshot.local.signalTlsError,
          requiresGuide: value.snapshot.permissions.requiresGuide,
          accountSignedIn: value.snapshot.account.signedIn,
          appLockEnabled: value.appLock?.enabled == true,
        ),
      ),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final isWindowsDesktop = WindowsHome.enabled;
    final isMac = _useMacHeader;
    final brightness = ShadTheme.of(context).brightness;
    final device = state.section == HomeSection.deviceDetail
        ? ref.watch(homeSelectedDeviceProvider)
        : null;
    final isFavorite =
        !isMac &&
        device != null &&
        ref.watch(
          farlinkControllerProvider.select(
            (value) => value.favoriteDeviceIds.contains(device.id),
          ),
        );

    final isDark = brightness == Brightness.dark;
    // The ellipsis and account bitmaps already encode 90% and 60% ink.
    // Only the fully opaque toolbar glyphs need the extra 60% tint.
    final ink = isDark ? const Color(0xFFFFFFFF) : const Color(0xFF000000);
    final strength = (_mainIsKey ?? true) || _menuTracking ? 1.0 : .5;
    final macInk = isMac ? ink.withValues(alpha: strength) : null;
    final toolInk = isMac ? ink.withValues(alpha: .6 * strength) : null;
    final actionButtons = <Widget>[
      if (!isMac || _nativeToolbar == false)
        Semantics(label: '关于 Farlink', button: true, child: _CapsuleIconButton(
          icon: HomeGlyph.about, color: toolInk,
          onTap: () => unawaited(showFarlinkAbout(context,
            ref.read(farlinkControllerProvider).snapshot.local.versionLabel)),
        )),
      ShadPopover(
        controller: _statusPopoverCtrl,
        anchor: const ShadAnchorAuto(offset: Offset(0, 8)),
        popover: (_) => StatusDetailPopover(onClose: _statusPopoverCtrl.hide),
        child: _CapsuleIconButton(
          key: const ValueKey('home-status-button'),
          icon: HomeGlyph.server,
          color: toolInk,
          dotColor: state.signalConnected
              ? (state.requiresGuide ? tokens.warning : null)
              : (state.signalTlsError ? tokens.warning : tokens.danger),
          onTap: _statusPopoverCtrl.toggle,
        ),
      ),
      DesktopAccountAndHistory(
        onAccount: widget.onOpenAccount,
        onShowUpdates: widget.onShowUpdates,
        builder: (openHistory, openAccount) => Row(
          mainAxisSize: MainAxisSize.min,
          children: [
            Semantics(
              label: '连接记录',
              button: true,
              child: _CapsuleIconButton(
                icon: HomeGlyph.history,
                color: toolInk,
                onTap: openHistory,
              ),
            ),
            _CapsuleIconButton(
              icon: HomeGlyph.account,
              color: macInk,
              dotColor: state.accountSignedIn ? tokens.onlineGreen : null,
              onTap: openAccount,
            ),
          ],
        ),
      ),
      if (state.appLockEnabled)
        Semantics(
          label: '立即锁定',
          button: true,
          child: _CapsuleIconButton(
            icon: HomeGlyph.lock,
            color: toolInk,
            onTap: () => ctrl.changeAppLock(AppLockAction.lock),
          ),
        ),
    ];

    final pageTitle = _buildLeftContext(
      state.section,
      device,
      isFavorite,
      tokens,
      ctrl,
      macInk,
    );
    if (isWindowsDesktop) {
      return Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          ColoredBox(
            color: WindowsHome.chrome(tokens),
            child: SizedBox(
              key: const ValueKey('windows-caption'),
              height: WindowsHome.caption,
              child: Row(
                children: [
                  Expanded(
                    child: GestureDetector(
                      behavior: HitTestBehavior.opaque,
                      onPanStart: (_) =>
                          unawaited(windowManager.startDragging()),
                      onDoubleTap: _toggleMaximized,
                    ),
                  ),
                  WindowsHomeToolbar(
                    onAccount: widget.onOpenAccount,
                    onDeviceInfo: widget.onDeviceInfo,
                    onShowUpdates: widget.onShowUpdates,
                  ),
                  Container(
                    margin: const EdgeInsets.symmetric(horizontal: 4),
                    width: 1,
                    height: 20,
                    color: tokens.textMuted.withValues(alpha: .2),
                  ),
                  _HomeWindowsCaptionControls(brightness: brightness),
                ],
              ),
            ),
          ),
          if (state.section != HomeSection.settings)
            LayoutBuilder(
              builder: (context, box) => Container(
                key: const ValueKey('windows-page-heading'),
                height: WindowsHome.heading,
                padding: EdgeInsets.symmetric(
                  horizontal: WindowsHome.gutter(box.maxWidth),
                ),
                child: Row(
                  children: [
                    Expanded(child: pageTitle),
                    if (state.section == HomeSection.favorites &&
                        widget.onAddFavorite != null)
                      ShadButton.outline(
                        onPressed: widget.onAddFavorite,
                        height: 32,
                        foregroundColor: tokens.textPrimary,
                        backgroundColor: WindowsHome.card(tokens),
                        padding: const EdgeInsets.symmetric(horizontal: 16),
                        child: const Text('添加收藏设备'),
                      ),
                  ],
                ),
              ),
            ),
        ],
      );
    }

    final headerForeground = Padding(
      padding: isMac
          ? const EdgeInsets.only(left: 36, right: 8)
          : const EdgeInsets.only(left: 28, right: 24),
      child: Row(
        children: [
          Expanded(child: pageTitle),
          if (isMac && _nativeToolbar == null)
            const SizedBox(width: 168, height: 36)
          else if (isMac && _nativeToolbar == true)
            MacHomeToolbar(
              onAccount: widget.onOpenAccount,
              onDeviceInfo: widget.onDeviceInfo,
              onShowUpdates: widget.onShowUpdates,
            )
          else if (isMac)
            MacGlassSurface(
              radius: 19,
              capsule: true,
              color: isDark ? tokens.softButtonBg : tokens.workspaceBg,
              child: Container(
                height: 38,
                padding: const EdgeInsets.symmetric(horizontal: 2),
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  spacing: 8,
                  children: actionButtons,
                ),
              ),
            )
          else
            Container(
              height: 34,
              padding: const EdgeInsets.symmetric(horizontal: 5),
              decoration: BoxDecoration(
                color: tokens.pillBg,
                borderRadius: farlinkFieldRadius,
                border: Border.all(color: tokens.border),
                boxShadow: isDark
                    ? null
                    : const [
                        BoxShadow(
                          color: Color(0x0A000000),
                          blurRadius: 8,
                          offset: Offset(0, 2),
                        ),
                      ],
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: actionButtons,
              ),
            ),
        ],
      ),
    );
    // Pan from anywhere in the title bar, including the spaces around icons.
    // Only the backdrop recognizes double taps, so a button tap is immediate.
    return Container(
      height: isMac ? 52 : 54,
      decoration: BoxDecoration(
        color: isMac ? tokens.workspaceBg : tokens.sidebarBg,
      ),
      foregroundDecoration: isMac
          ? BoxDecoration(
              border: Border(
                bottom: BorderSide(color: tokens.separator, width: 0.5),
              ),
            )
          : null,
      child: Row(
        children: [
          Expanded(
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onPanStart: (_) => unawaited(
                Platform.isMacOS
                    ? FarlinkNativeBridge.startMainWindowDrag()
                    : windowManager.startDragging(),
              ),
              child: Stack(
                fit: StackFit.expand,
                children: [
                  GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onDoubleTap: _toggleMaximized,
                  ),
                  headerForeground,
                ],
              ),
            ),
          ),
        ],
      ),
    );
  }

  Future<void> _toggleMaximized() async {
    if (Platform.isMacOS) {
      await FarlinkNativeBridge.zoomMainWindow();
    } else if (await windowManager.isMaximized()) {
      await windowManager.unmaximize();
    } else {
      await windowManager.maximize();
    }
  }

  Widget _buildLeftContext(
    HomeSection section,
    DeviceEntry? device,
    bool isFav,
    FarlinkTokens tokens,
    FarlinkController ctrl,
    Color? macInk,
  ) {
    final isMac = _useMacHeader;
    final windows = WindowsHome.enabled;
    final titleStyle = TextStyle(
      fontSize: windows
          ? 24
          : isMac
          ? 15
          : 16,
      fontWeight: windows ? FontWeight.w700 : FontWeight.w600,
      color: tokens.textPrimary,
    );
    if (section == HomeSection.deviceDetail && device != null) {
      final isOnline =
          device.online ||
          device.connected ||
          (device.lan && !device.presenceKnown);
      final rename = _DeviceAction(
        'rename',
        windows ? '重命名' : '修改备注',
        HomeGlyph.rename,
        'pencil',
        () => widget.onRenameDevice(device),
      );
      final actions = <_DeviceAction>[
        if (windows) rename,
        if (!isMac)
          _DeviceAction(
            'favorite',
            isFav ? '取消收藏' : '添加到收藏',
            HomeGlyph.bookmark,
            isFav ? 'bookmark.fill' : 'bookmark',
            () => ctrl.toggleFavorite(device.id),
          ),
        if (!isMac && device.wakeMac.isNotEmpty)
          _DeviceAction(
            'wake',
            '远程开机',
            HomeGlyph.wakeMenu,
            'power',
            () => ctrl.wakeDevice(device.wakeMac, deviceId: device.id),
          ),
        if (!windows) rename,
        if (widget.onEditPreferences case final edit?)
          _DeviceAction(
            'preferences',
            '设备偏好设置',
            HomeGlyph.preferences,
            'gearshape',
            () => edit(device),
          ),
        _DeviceAction(
          'delete',
          '删除设备',
          HomeGlyph.delete,
          'trash',
          () => widget.onDeleteDevice(device),
        ),
      ];
      return Row(
        children: [
          IgnorePointer(
            child: Container(
              height: isMac
                  ? null
                  : windows
                  ? 24
                  : 22,
              constraints: isMac ? const BoxConstraints(minHeight: 20, minWidth: 50) : null,
              padding: isMac && isOnline
                  ? const EdgeInsets.only(left: 6, right: 10)
                  : const EdgeInsets.symmetric(horizontal: 8),
              decoration: BoxDecoration(
                color: isOnline ? tokens.badgeDarkBg
                    : isMac && ShadTheme.of(context).brightness == Brightness.light
                    ? const Color(0xffe5e5e5) : tokens.softButtonBg,
                borderRadius: BorderRadius.circular(
                  windows
                      ? 12
                      : isMac
                      ? 10
                      : 11,
                ),
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                mainAxisAlignment: MainAxisAlignment.center,
                children: [
                  if ((!isMac && !windows) || isOnline)
                    Container(
                      width: isMac ? 8 : 6.5,
                      height: isMac ? 8 : 6.5,
                      decoration: BoxDecoration(
                        shape: BoxShape.circle,
                        color: isOnline ? tokens.onlineGreen : tokens.tileGray,
                      ),
                    ),
                  SizedBox(
                    width: windows
                        ? (isOnline ? 4 : 0)
                        : isMac
                        ? (isOnline ? 3 : 0)
                        : 5,
                  ),
                  Text(
                    isOnline ? '在线' : '离线',
                    style: TextStyle(
                      fontSize: windows ? 12 : 11.5,
                      fontWeight: isMac ? FontWeight.w600 : FontWeight.w500,
                      color: isOnline
                          ? const Color(0xFFFFFFFF)
                          : tokens.textSecondary,
                    ),
                  ),
                ],
              ),
            ),
          ),
          SizedBox(
            width: windows
                ? 8
                : isMac
                ? 11
                : 10,
          ),
          Flexible(
            child: IgnorePointer(
              child: Text(
                device.displayName.isNotEmpty ? device.displayName : device.id,
                maxLines: isMac || windows ? 1 : null,
                overflow: TextOverflow.ellipsis,
                style: (windows || isMac) && !isOnline
                    ? titleStyle.copyWith(color: tokens.textSecondary)
                    : titleStyle,
              ),
            ),
          ),
          const SizedBox(width: 4),
          if (windows)
            _WindowsDeviceMenu(
              key: ValueKey(device.id),
              deviceId: device.id,
              actions: actions,
            )
          else
            ShadPopover(
              controller: _deviceMoreCtrl,
              anchor: isMac
                  ? const ShadAnchorAuto(offset: Offset.zero)
                  : const ShadAnchorAuto(offset: Offset(0, 6)),
              popover: (_) => _DeviceMorePopover(
                actions: actions,
                onDismiss: _deviceMoreCtrl.hide,
              ),
              child: Builder(
                builder: (anchor) => _IconTapTarget(
                  icon: HomeGlyph.titleMore,
                  color: macInk ?? tokens.textPrimary,
                  selected: _menuTracking,
                  onTap: isMac
                      ? () =>
                            unawaited(_showDeviceMenu(anchor, device, actions))
                      : _deviceMoreCtrl.toggle,
                ),
              ),
            ),
        ],
      );
    }

    if (section == HomeSection.settings) {
      return const SizedBox.shrink();
    }

    final title = switch (section) {
      HomeSection.allDevices => '全部设备',
      HomeSection.remoteAssist => '远程协助',
      HomeSection.favorites => '收藏设备',
      HomeSection.deviceDetail => '我的设备',
      HomeSection.settings => '设置',
    };
    return IgnorePointer(
      child: Text(
        title,
        maxLines: isMac || windows ? 1 : null,
        overflow: isMac || windows ? TextOverflow.ellipsis : null,
        style: titleStyle,
      ),
    );
  }
}

class _CapsuleIconButton extends StatefulWidget {
  const _CapsuleIconButton({
    super.key,
    required this.icon,
    required this.onTap,
    this.color,
    this.dotColor,
  });

  final HomeGlyph icon;
  final VoidCallback onTap;
  final Color? color;
  final Color? dotColor;

  @override
  State<_CapsuleIconButton> createState() => _CapsuleIconButtonState();
}

class _CapsuleIconButtonState extends State<_CapsuleIconButton> {
  bool _hovered = false;
  bool _pressed = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isMac = _useMacHeader;
    final hoverBg = isMac ? tokens.softButtonHoverBg : tokens.sidebarHoverBg;
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = _pressed = false),
      child: GestureDetector(
        behavior: isMac ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        onTapDown: isMac ? (_) => setState(() => _pressed = true) : null,
        onTapUp: isMac ? (_) => setState(() => _pressed = false) : null,
        onTapCancel: isMac ? () => setState(() => _pressed = false) : null,
        child: Container(
          width: WindowsHome.enabled ? 48 : 36,
          height: WindowsHome.enabled
              ? 44
              : isMac
              ? 36
              : 28,
          decoration: BoxDecoration(
            color: _pressed
                ? tokens.textPrimary.withValues(alpha: .15)
                : _hovered
                ? hoverBg
                : hoverBg.withValues(alpha: 0),
            borderRadius: isMac
                ? BorderRadius.circular(18)
                : farlinkButtonRadius,
          ),
          child: Stack(
            alignment: Alignment.center,
            children: [
              HomeIcon(
                widget.icon,
                size: widget.icon == HomeGlyph.account ? 22 : 20,
                width: widget.icon == HomeGlyph.account ? 34 : null,
                color:
                    widget.color ??
                    (_hovered
                        ? tokens.textPrimary
                        : widget.icon == HomeGlyph.server
                        ? tokens.textMuted
                        : tokens.textSecondary),
                semanticLabel: switch (widget.icon) {
                  HomeGlyph.server => '服务状态',
                  HomeGlyph.account => '账号与同步',
                  _ => null,
                },
              ),
              if (widget.dotColor != null)
                Positioned(
                  right: 7,
                  top: isMac ? 8 : 4,
                  child: Container(
                    width: 6,
                    height: 6,
                    decoration: BoxDecoration(
                      shape: BoxShape.circle,
                      color: widget.dotColor,
                    ),
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

class _IconTapTarget extends StatefulWidget {
  const _IconTapTarget({
    required this.icon,
    required this.color,
    required this.selected,
    required this.onTap,
  });

  final HomeGlyph icon;
  final Color color;
  final bool selected;
  final VoidCallback onTap;

  @override
  State<_IconTapTarget> createState() => _IconTapTargetState();
}

class _IconTapTargetState extends State<_IconTapTarget> {
  bool _hovered = false;
  bool _pressed = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isMac = _useMacHeader;
    if (WindowsHome.enabled) {
      return GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: widget.onTap,
        child: WindowsHomeFeedback(
          builder: (state) => HomeIcon(
            widget.icon,
            size: 32,
            windowsState: widget.selected ? WidgetState.pressed : state,
            color: widget.color,
            semanticLabel: '更多设备操作',
          ),
        ),
      );
    }
    return MouseRegion(
      cursor: SystemMouseCursors.basic,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = _pressed = false),
      child: GestureDetector(
        behavior: isMac ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        onTapDown: isMac ? (_) => setState(() => _pressed = true) : null,
        onTapUp: isMac ? (_) => setState(() => _pressed = false) : null,
        onTapCancel: isMac ? () => setState(() => _pressed = false) : null,
        child: Container(
          width: isMac ? 30 : 26,
          height: isMac ? 30 : 26,
          decoration: BoxDecoration(
            color: widget.selected || _pressed
                ? tokens.textPrimary.withValues(alpha: .15)
                : _hovered
                ? tokens.sidebarHoverBg
                : tokens.sidebarHoverBg.withValues(alpha: 0),
            borderRadius: isMac
                ? BorderRadius.circular(15)
                : farlinkCompactButtonRadius,
          ),
          alignment: Alignment.center,
          child: HomeIcon(
            widget.icon,
            size: 20,
            color: widget.color,
            semanticLabel: '更多设备操作',
          ),
        ),
      ),
    );
  }
}

class _HomeWindowsCaptionControls extends StatefulWidget {
  const _HomeWindowsCaptionControls({required this.brightness});

  final Brightness brightness;

  @override
  State<_HomeWindowsCaptionControls> createState() =>
      _HomeWindowsCaptionControlsState();
}

class _HomeWindowsCaptionControlsState
    extends State<_HomeWindowsCaptionControls>
    with WindowListener {
  bool _maximized = false;

  @override
  void initState() {
    super.initState();
    try {
      windowManager.addListener(this);
      windowManager
          .isMaximized()
          .then((value) {
            if (mounted) setState(() => _maximized = value);
          })
          .catchError((Object _) {});
    } catch (_) {}
  }

  @override
  void dispose() {
    try {
      windowManager.removeListener(this);
    } catch (_) {}
    super.dispose();
  }

  @override
  void onWindowMaximize() {
    if (mounted) setState(() => _maximized = true);
  }

  @override
  void onWindowUnmaximize() {
    if (mounted) setState(() => _maximized = false);
  }

  @override
  Widget build(BuildContext context) => Row(
    mainAxisSize: MainAxisSize.min,
    children: [
      Semantics(
        label: '最小化',
        child: WindowCaptionButton.minimize(
          brightness: widget.brightness,
          onPressed: () {
            windowManager.minimize().catchError((Object _) {});
          },
        ),
      ),
      Semantics(
        label: _maximized ? '还原窗口' : '最大化',
        child: _maximized
            ? WindowCaptionButton.unmaximize(
                brightness: widget.brightness,
                onPressed: () {
                  windowManager.unmaximize().catchError((Object _) {});
                },
              )
            : WindowCaptionButton.maximize(
                brightness: widget.brightness,
                onPressed: () {
                  windowManager.maximize().catchError((Object _) {});
                },
              ),
      ),
      Semantics(
        label: '关闭窗口',
        child: WindowCaptionButton.close(
          brightness: widget.brightness,
          onPressed: () {
            windowManager.close().catchError((Object _) {});
          },
        ),
      ),
    ],
  );
}

class _DeviceAction {
  const _DeviceAction(this.id, this.label, this.icon, this.symbol, this.invoke);

  final String id;
  final String label;
  final HomeGlyph icon;
  final String symbol;
  final VoidCallback invoke;
}

class _WindowsDeviceMenu extends ConsumerStatefulWidget {
  const _WindowsDeviceMenu({
    required super.key,
    required this.deviceId,
    required this.actions,
  });

  final String deviceId;
  final List<_DeviceAction> actions;

  @override
  ConsumerState<_WindowsDeviceMenu> createState() => _WindowsDeviceMenuState();
}

class _WindowsDeviceMenuState extends ConsumerState<_WindowsDeviceMenu> {
  static const _rowHeight = 32.0;
  static const _gap = 4.0;
  final _portal = OverlayPortalController();

  void _close() => setState(_portal.hide);

  void _invoke(_DeviceAction action) {
    _close();
    // The selection can change between pointer down and the next frame.
    final state = ref.read(farlinkControllerProvider);
    if (state.section != HomeSection.deviceDetail ||
        ref.read(homeSelectedDeviceProvider)?.id != widget.deviceId) {
      return;
    }
    if (action.id == 'refresh' &&
        (!state.snapshot.account.signedIn || state.snapshot.account.busy)) {
      return;
    }
    action.invoke();
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final account = ref.watch(
      farlinkControllerProvider.select(
        (s) => (
          signedIn: s.snapshot.account.signedIn,
          busy: s.snapshot.account.busy,
        ),
      ),
    );
    final actions = [
      if (account.signedIn)
        _DeviceAction(
          'refresh',
          '刷新',
          HomeGlyph.refresh,
          '',
          ref.read(farlinkControllerProvider.notifier).accountSync,
        ),
      ...widget.actions,
    ];
    final menu = TapRegion(
      groupId: _portal,
      onTapOutside: (_) => _close(),
      child: CallbackShortcuts(
        bindings: {const SingleActivator(LogicalKeyboardKey.escape): _close},
        child: Focus(
          autofocus: true,
          child: _panel(tokens, actions, account.busy),
        ),
      ),
    );
    return OverlayPortal.overlayChildLayoutBuilder(
      controller: _portal,
      overlayChildBuilder: (context, info) {
        final anchor = MatrixUtils.transformRect(
          info.childPaintTransform,
          Offset.zero & info.childSize,
        );
        final size = info.overlaySize;
        final width = math.min(200.0, size.width);
        final left = (anchor.center.dx - width / 2).clamp(
          0.0,
          size.width - width,
        );
        final below = size.height - anchor.bottom - _gap;
        final above = anchor.top - _gap;
        final height = actions.length * _rowHeight + 8;
        final flip = below < height && above > below;
        final available = math.max(0.0, flip ? above : below);
        final visibleHeight = math.min(height, available);
        return Positioned(
          left: left,
          top: flip ? above - visibleHeight : anchor.bottom + _gap,
          width: width,
          height: visibleHeight,
          child: menu,
        );
      },
      child: TapRegion(
        groupId: _portal,
        child: _IconTapTarget(
          icon: HomeGlyph.titleMore,
          color: tokens.textPrimary,
          selected: _portal.isShowing,
          onTap: () => setState(_portal.toggle),
        ),
      ),
    );
  }

  Widget _panel(FarlinkTokens tokens, List<_DeviceAction> actions, bool busy) {
    // The existing portal owns placement, focus dismissal and device identity.
    // A route-based flyout would survive when the selected device disappears.
    return WindowsFluent(
      child: fluent.FlyoutContent(
        key: const ValueKey('windows-device-menu'),
        shape: RoundedRectangleBorder(
          borderRadius: BorderRadius.circular(8),
          side: BorderSide(color: tokens.border),
        ),
        padding: const EdgeInsets.all(3),
        color: tokens.pillBg,
        child: SingleChildScrollView(
          primary: false,
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              for (final action in actions)
                SizedBox(
                  key: ValueKey(action.id),
                  height: _rowHeight,
                  child: fluent.FlyoutListTile(
                    margin: EdgeInsets.zero,
                    onPressed: action.id == 'refresh' && busy
                        ? null
                        : () => _invoke(action),
                    icon: Padding(
                      padding: const EdgeInsets.only(left: 1, right: 3),
                      child: HomeIcon(action.icon, size: 16),
                    ),
                    text: SizedBox(
                      height: _rowHeight - 8,
                      child: Align(
                        alignment: Alignment.centerLeft,
                        child: Text(
                          action.label,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: TextStyle(
                            fontSize: 14,
                            color: action.id == 'delete' ? tokens.danger : null,
                          ),
                        ),
                      ),
                    ),
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

class _DeviceMorePopover extends StatelessWidget {
  const _DeviceMorePopover({required this.actions, required this.onDismiss});

  final List<_DeviceAction> actions;
  final VoidCallback onDismiss;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final isMac = _useMacHeader;
    final radius = isMac ? BorderRadius.circular(12) : farlinkPanelRadius;
    const shadow = [
      BoxShadow(color: Color(0x1A000000), blurRadius: 16, offset: Offset(0, 6)),
    ];
    final panel = Container(
      width: isMac ? 144 : 164,
      padding: const EdgeInsets.symmetric(vertical: 5),
      decoration: isMac
          ? null
          : BoxDecoration(
              color: isDark ? tokens.pillBg : const Color(0xFFFFFFFF),
              borderRadius: radius,
              border: Border.all(color: tokens.border),
              boxShadow: shadow,
            ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          for (final action in actions) ...[
            if (action.id == 'delete')
              Container(
                height: isMac ? 0.5 : 1,
                margin: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
                color: tokens.separator,
              ),
            _PopoverMenuItem(
              icon: action.icon,
              label: action.label,
              destructive: action.id == 'delete',
              onTap: () {
                onDismiss();
                action.invoke();
              },
            ),
          ],
        ],
      ),
    );
    if (!isMac) return panel;
    return MacGlassSurface(radius: 12, color: tokens.pillBg, child: panel);
  }
}

class _PopoverMenuItem extends StatefulWidget {
  const _PopoverMenuItem({
    required this.icon,
    required this.label,
    required this.onTap,
    this.destructive = false,
  });

  final HomeGlyph icon;
  final String label;
  final VoidCallback onTap;
  final bool destructive;

  @override
  State<_PopoverMenuItem> createState() => _PopoverMenuItemState();
}

class _PopoverMenuItemState extends State<_PopoverMenuItem> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isMac = _useMacHeader;
    final accentHover = isMac && _hovered;
    final hoverBg = accentHover
        ? (widget.destructive ? tokens.danger : tokens.brandBlue)
        : (_hovered
              ? tokens.sidebarHoverBg
              : tokens.sidebarHoverBg.withValues(alpha: 0));
    final fg = accentHover
        ? (widget.destructive ? const Color(0xFFFFFFFF) : tokens.onBrand)
        : (widget.destructive ? tokens.danger : tokens.textPrimary);
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: isMac ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        child: Container(
          height: isMac ? null : 30,
          constraints: isMac ? const BoxConstraints(minHeight: 24) : null,
          margin: const EdgeInsets.symmetric(horizontal: 5),
          padding: EdgeInsets.symmetric(horizontal: isMac ? 7 : 9),
          decoration: BoxDecoration(
            color: hoverBg,
            borderRadius: isMac
                ? BorderRadius.circular(5)
                : farlinkCompactButtonRadius,
          ),
          child: Row(
            children: [
              HomeIcon(widget.icon, size: 18, color: fg),
              SizedBox(width: isMac ? 6 : 8),
              if (isMac)
                Flexible(
                  child: Text(
                    widget.label,
                    style: TextStyle(fontSize: 13, color: fg),
                  ),
                )
              else
                Text(widget.label, style: TextStyle(fontSize: 12.5, color: fg)),
            ],
          ),
        ),
      ),
    );
  }
}

import 'dart:io';

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart'
    show LucideIcons, ShadIconButton, ShadTheme;

import 'windows_home_svg.dart';

/// Desktop artwork and the original icon for pages shared with mobile.
/// Platform tiles are always full colour and have their own mobile renderer.
enum HomeGlyph {
  myDevices('home_device_mine_icon', LucideIcons.monitorSmartphone),
  allDevices.artwork('home_device_all_device_icon', LucideIcons.grid2x2),
  assistance('home_device_assistance_icon', LucideIcons.scan),
  startAssist.artwork('home_device_assistance_launch_icon', LucideIcons.radio),
  favorites.artwork(
    'home_device_assistance_favorite_icon',
    LucideIcons.bookmark,
  ),
  settings('icon_setting_menu_nromal_normal', LucideIcons.settings),
  settingsSelected('icon_setting_menu_nromal_selected', LucideIcons.settings),
  network('icon_network_menu_normal', LucideIcons.globe),
  lan(null, LucideIcons.network),
  server(null, LucideIcons.server),
  history(null, LucideIcons.bell),
  up('home_device_top_arrow_black', LucideIcons.chevronUp),
  down('icon_spilt_home_second_screen_down', LucideIcons.chevronDown),
  right('icon_spilt_home_second_screen_right', LucideIcons.chevronRight),
  arrowRight('icon_arrow_right_24_N', LucideIcons.chevronRight),
  account('icon_spilt_home_top_user_info_rest', LucideIcons.circleUser),
  lock('icon_spilt_home_question_safe_lock_normal', LucideIcons.lock),
  titleMore('icon_device_title_more', LucideIcons.ellipsisVertical),
  bookmark(null, LucideIcons.bookmark),
  wakeMenu('icon_device_wake_on_lan', LucideIcons.power),
  rename('icon_device_rename', LucideIcons.pencil),
  preferences(
    'icon_spilt_home_top_user_info_setting_normal',
    LucideIcons.slidersHorizontal,
  ),
  delete('icon_device_remove', LucideIcons.trash2),
  detail('icon_device_list_detail_N', LucideIcons.info),
  emptyFavorites.artwork('img_assist_empty', LucideIcons.packageOpen),
  shutdown('icon_device_toolbar_shutdown', LucideIcons.powerOff),
  reboot('icon_device_toolbar_reboot', LucideIcons.rotateCw),
  viewMode('icon_device_toolbar_view_mode', LucideIcons.monitorPlay),
  fileTransfer('icon_device_toolbar_file_transfer', LucideIcons.folderSync),
  wake('icon_device_toolbar_wake_on_lan', LucideIcons.power),
  portMapping('icon_device_toolbar_port_mapping', LucideIcons.cable),
  tools('icon_device_tool_more', LucideIcons.layoutGrid),
  enterDesktop('icon_arrow_right_18', LucideIcons.arrowRight),
  controlled('icon_wallpaper_controlled', LucideIcons.monitorCheck),
  restartPreview.artwork('icon_wallpaper_restart', LucideIcons.power),
  wakeDisk.artwork('icon_wallpaper_restart_board'),
  wakeLoading.artwork('icon_wallpaper_restart_loading'),
  wakeTip.artwork('icon_device_lise_tips_14'),
  manageApps('icon_device_app_manager_normal', LucideIcons.layoutGrid),
  check('icon_recipient_have_set_code', LucideIcons.check),
  addApp('icon_device_plusapp', LucideIcons.plus),
  removeApp.artwork('icon_device_delete', LucideIcons.minus),
  defaultApp.artwork('home_device_app_default_icon', LucideIcons.appWindow),
  moreFileTransfer('icon_device_more_file_transfer', LucideIcons.folderSync),
  moreViewMode('icon_device_more_view_mode', LucideIcons.monitorPlay),
  morePortMapping('icon_device_more_port_mapping', LucideIcons.cable),
  moreWake('icon_device_more_wake_on_lan', LucideIcons.power),
  search('icon_search_normal', LucideIcons.search),
  refresh('icon_device_refresh', LucideIcons.refreshCw),
  loading('wait_assist_loading', LucideIcons.loaderCircle),
  copy(null, LucideIcons.copy),
  eye('icon_eyes_open_24_N', LucideIcons.eye),
  eyeOff('icon_eyes_close_24_N', LucideIcons.eyeOff),
  refreshPassword('icon_recipient_refresh_now_N', LucideIcons.refreshCw),
  edit('icon_assist_menu_edit', LucideIcons.pencil),
  close('control_icon_close_new', LucideIcons.x),
  screenCapture.artwork('icon_system_screen_capture', LucideIcons.monitorCheck),
  accessibility.artwork(
    'icon_system_accessibility',
    LucideIcons.mousePointerClick,
  ),
  session('icon_top_controlled_computer', LucideIcons.monitor),
  controlCount('icon_device_controlling_count_blue', null),
  controlArrow('icon_top_controlled_arrow', null),
  controlBanner.artwork('icon_top_controlled_bg'),
  controllerMac.artwork('icon_macospc_40'),
  controllerWindows.artwork('icon_winpc_40'),
  controllerLinux.artwork('icon_linuxpc_40'),
  controllerAndroid.artwork('icon_android_40'),
  controllerTV.artwork('icon_androidtv_40'),
  controllerPhone.artwork('icon_iphone_40'),
  security('icon_control_menu_safe', LucideIcons.shieldCheck),
  warning.artwork('common_toast_warn', LucideIcons.shieldAlert),
  palette(null, LucideIcons.palette),
  preview('icon_control_menu_quality', LucideIcons.image),
  logout('icon_spilt_home_top_user_info_logout', LucideIcons.logOut),
  menuWindow('icon_control_menu_window', LucideIcons.appWindow),
  menuSound('icon_control_menu_sound', LucideIcons.volume2),
  menuDevice('icon_control_menu_device', LucideIcons.mouse),
  menuTool('icon_control_menu_tool', LucideIcons.box),
  menuMore('icon_control_menu_more', LucideIcons.layoutGrid),
  menuFullScreen('icon_control_menu_fullscreen', LucideIcons.maximize2),
  menuExit('icon_control_menu_quit_control', LucideIcons.logOut),
  menuSwitch('icon_control_menu_switch_next_screen', LucideIcons.repeat),
  menuVirtual('icon_control_menu_display_virtual', LucideIcons.squarePlus),
  menuSuper('icon_control_menu_display_super', LucideIcons.sparkles),
  menuRemove('icon_control_menu_remove_virtual_screen', LucideIcons.minus),
  smallWindowOpacity('icon_control_menu_opacity', LucideIcons.blend),
  menuFiles('icon_control_menu_file_transfer', LucideIcons.folderSync),
  menuMouse('icon_control_menu_mouse', LucideIcons.mouse),
  display('icon_control_menu_display', LucideIcons.monitor),
  update('icon_spilt_home_question_update_normal', LucideIcons.refreshCw),
  about('icon_spilt_home_question_about_normal', LucideIcons.info),
  smallWindow(
    'icon_control_menu_small_window_mode',
    LucideIcons.pictureInPicture2,
  ),
  clipboard(null, LucideIcons.clipboardCheck),
  trusted(null, LucideIcons.userCheck),
  mic('icon_control_menu_microphone', LucideIcons.mic),
  privacy('icon_control_menu_privacy', LucideIcons.eyeOff),
  keyboard('icon_shortcut_menu_nromal_normal', LucideIcons.keyboard),
  shortcuts('icon_control_menu_shortcut_config', LucideIcons.command),
  folder.artwork('icon_file_folder', LucideIcons.folderDown),
  openFolder('icon_file_openfolder', LucideIcons.folder),
  winOnline.artwork('icon_device_win_20_on'),
  winOffline.artwork('icon_device_win_20_off'),
  winLarge.artwork('icon_device_win_32_on'),
  macosOnline.artwork('icon_device_macos_20_on'),
  macosOffline.artwork('icon_device_macos_20_off'),
  macosLarge.artwork('icon_device_macos_32_on'),
  linuxOnline.artwork('icon_device_linux_20_on'),
  linuxOffline.artwork('icon_device_linux_20_off'),
  linuxLarge.artwork('icon_device_linux_32_on'),
  androidOnline.artwork('icon_device_android_20_on'),
  androidOffline.artwork('icon_device_android_20_off'),
  androidLarge.artwork('icon_device_android_32_on'),
  iosOnline.artwork('icon_device_ios_20_on'),
  iosOffline.artwork('icon_device_ios_20_off'),
  iosLarge.artwork('icon_device_ios_32_on'),
  harmonyOnline.artwork('icon_device_harmony_20_on'),
  harmonyOffline.artwork('icon_device_harmony_20_off'),
  harmonyLarge.artwork('icon_device_harmony_32_on'),
  tvOnline.artwork('icon_device_tv_20_on'),
  tvOffline.artwork('icon_device_tv_20_off'),
  tvLarge.artwork('icon_device_tv_32_on');

  const HomeGlyph(this._asset, this.mobileIcon) : fullColor = false;
  const HomeGlyph.artwork(this._asset, [this.mobileIcon]) : fullColor = true;

  final String? _asset;
  final IconData? mobileIcon;
  final bool fullColor;

  String? get assetPath =>
      _asset == null ? null : 'assets/home_icons/$_asset.png';

  // Original 2x renditions keep the thin strokes and alpha masks intact.
  String? get macToolbarAsset => switch (this) {
    titleMore ||
    account ||
    shutdown ||
    reboot ||
    wake ||
    viewMode ||
    fileTransfer ||
    portMapping ||
    tools => 'assets/home_icons/mac_$_asset.png',
    _ => null,
  };
}

class HomeIcon extends StatelessWidget {
  const HomeIcon(
    this.glyph, {
    super.key,
    this.size,
    this.width,
    this.color,
    this.semanticLabel,
    this.windowsAsset,
    this.windowsState,
  });

  final HomeGlyph glyph;
  final double? size;
  final double? width;
  final Color? color;
  final String? semanticLabel;

  /// Opt in at the call site for glyphs shared with settings or session menus.
  /// Asset stems omit the Windows home prefix and the SVG extension.
  final String? windowsAsset;
  final WidgetState? windowsState;

  String? _windowsArtwork(double height) {
    if (windowsAsset != null) return windowsAsset;
    final variant = WindowsHomeSvg.variant(windowsState);
    final large = height >= 40 ? 40 : 32;
    final offline = height >= 32 ? 32 : 20;
    return switch (glyph) {
      HomeGlyph.titleMore => 'device_title_more_$variant',
      HomeGlyph.allDevices => 'all_device_20',
      HomeGlyph.startAssist => 'start_remote_assistant',
      HomeGlyph.favorites => 'device_favorites',
      HomeGlyph.emptyFavorites => 'empty_favorites',
      HomeGlyph.addApp => 'add_app',
      HomeGlyph.manageApps => 'app_manager_$variant',
      HomeGlyph.removeApp => switch (windowsState) {
        WidgetState.pressed => 'remove_app_pressed',
        WidgetState.hovered => 'remove_app_hover',
        _ => 'remove_app_normal',
      },
      HomeGlyph.defaultApp => 'app_icon_failed',
      HomeGlyph.enterDesktop => 'desktop_arrow_$variant',
      HomeGlyph.controlled => 'desktop_connected',
      HomeGlyph.winOnline => 'win_online_20',
      HomeGlyph.winOffline => 'win_offline_$offline',
      HomeGlyph.winLarge => 'win_online_$large',
      HomeGlyph.macosOnline => 'ios_mac_online_20',
      HomeGlyph.macosOffline => 'ios_mac_offline_$offline',
      HomeGlyph.macosLarge => 'ios_mac_online_$large',
      HomeGlyph.linuxOnline => 'linux_online_20',
      HomeGlyph.linuxOffline => 'linux_offline_$offline',
      HomeGlyph.linuxLarge => 'linux_online_$large',
      HomeGlyph.androidOnline => 'an_phone_online_20',
      HomeGlyph.androidOffline => 'an_phone_offline_$offline',
      HomeGlyph.androidLarge => 'an_phone_online_$large',
      HomeGlyph.iosOnline => 'ios_phone_online_20',
      HomeGlyph.iosOffline => 'ios_phone_offline_$offline',
      HomeGlyph.iosLarge => 'ios_phone_online_$large',
      HomeGlyph.tvOnline => 'dev_tv_online',
      HomeGlyph.tvOffline =>
        height >= 32 ? 'an_tv_offline_32' : 'dev_tv_offline',
      HomeGlyph.tvLarge => 'an_tv_online_$large',
      HomeGlyph.harmonyLarge => 'hmos_online_32',
      _ => null,
    };
  }

  static bool isMobile(BuildContext context) =>
      Platform.isAndroid ||
      Platform.isIOS ||
      (MediaQuery.maybeSizeOf(context)?.width ?? double.infinity) < 720;

  static HomeGlyph? platformGlyph(
    String normalized, {
    required bool online,
    required double size,
  }) {
    final variants = switch (normalized) {
      'windows' => (
        HomeGlyph.winOnline,
        HomeGlyph.winOffline,
        HomeGlyph.winLarge,
      ),
      'macos' => (
        HomeGlyph.macosOnline,
        HomeGlyph.macosOffline,
        HomeGlyph.macosLarge,
      ),
      'linux' => (
        HomeGlyph.linuxOnline,
        HomeGlyph.linuxOffline,
        HomeGlyph.linuxLarge,
      ),
      'android' => (
        HomeGlyph.androidOnline,
        HomeGlyph.androidOffline,
        HomeGlyph.androidLarge,
      ),
      'ios' => (HomeGlyph.iosOnline, HomeGlyph.iosOffline, HomeGlyph.iosLarge),
      'harmony' || 'harmonyos' => (
        HomeGlyph.harmonyOnline,
        HomeGlyph.harmonyOffline,
        HomeGlyph.harmonyLarge,
      ),
      'tv' || 'androidtv' => (
        HomeGlyph.tvOnline,
        HomeGlyph.tvOffline,
        HomeGlyph.tvLarge,
      ),
      _ => null,
    };
    if (variants == null) return null;
    if (!online) return variants.$2;
    return size >= 32 ? variants.$3 : variants.$1;
  }

  @override
  Widget build(BuildContext context) {
    final theme = IconTheme.of(context);
    final height = size ?? theme.size ?? 20;
    if (glyph.mobileIcon != null && isMobile(context)) {
      return Icon(
        glyph.mobileIcon,
        size: height,
        color: color,
        semanticLabel: semanticLabel,
      );
    }
    final tint =
        color ??
        theme.color ??
        DefaultTextStyle.of(context).style.color ??
        const Color(0xff1a1a1a);
    final windows = defaultTargetPlatform == TargetPlatform.windows;
    final nativeTool =
        !windows &&
            Platform.isMacOS &&
            (height == 20 || (glyph == HomeGlyph.account && height == 22)) &&
            MediaQuery.maybeDevicePixelRatioOf(context) == 2
        ? glyph.macToolbarAsset
        : null;
    final path = nativeTool ?? glyph.assetPath;
    Widget image = path == null
        ? CustomPaint(painter: _HomeLinePainter(glyph, tint))
        : Image.asset(
            path,
            fit: BoxFit.contain,
            excludeFromSemantics: true,
            color: glyph.fullColor ? null : tint,
            colorBlendMode: BlendMode.srcIn,
            filterQuality: nativeTool != null
                ? FilterQuality.none
                : glyph.fullColor
                ? FilterQuality.medium
                : FilterQuality.high,
          );
    if (windows) {
      final name = _windowsArtwork(height);
      if (name != null) {
        image = WindowsHomeSvg(
          name,
          color: glyph.fullColor ? null : tint,
          fallback: image,
        );
      }
    }
    return Semantics(
      label: semanticLabel,
      child: SizedBox(height: height, width: width ?? height, child: image),
    );
  }
}

/// Retains the primary dialog's close affordance and hit area.
class HomeDialogClose extends StatelessWidget {
  const HomeDialogClose({super.key});

  @override
  Widget build(BuildContext context) {
    final foreground = ShadTheme.of(context).colorScheme.foreground;
    return ShadIconButton.ghost(
      icon: HomeIcon(
        HomeGlyph.close,
        size: HomeIcon.isMobile(context) ? 16 : 18,
        semanticLabel: '关闭对话框',
      ),
      width: 20,
      height: 20,
      padding: EdgeInsets.zero,
      foregroundColor: foreground.withValues(alpha: .5),
      hoverBackgroundColor: const Color(0x00000000),
      hoverForegroundColor: foreground,
      pressedForegroundColor: foreground,
      onPressed: () => Navigator.of(context).pop(),
    );
  }
}

/// Outlines for Farlink actions without a matching desktop asset. Coordinates
/// use the same 20 pt grid and rounded ends as the device toolbar.
class _HomeLinePainter extends CustomPainter {
  const _HomeLinePainter(this.glyph, this.color);
  final HomeGlyph glyph;
  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final stroke = Paint()
      ..color = color
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.35
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round;
    final fill = Paint()..color = color;
    void box(double left, double top, double w, double h, double radius) =>
        canvas.drawRRect(
          RRect.fromRectAndRadius(
            Rect.fromLTWH(left, top, w, h),
            Radius.circular(radius),
          ),
          stroke,
        );
    void line(double x, double y, double x2, double y2) =>
        canvas.drawLine(Offset(x, y), Offset(x2, y2), stroke);
    canvas.save();
    canvas.scale(size.width / 20, size.height / 20);
    switch (glyph) {
      case HomeGlyph.history:
        canvas.drawPath(
          Path()
            ..moveTo(8.5, 4)
            ..arcToPoint(
              const Offset(11.5, 4),
              radius: const Radius.circular(1.5),
            )
            ..cubicTo(17.5, 5.6, 13, 10, 17.1, 13.25)
            ..quadraticBezierTo(18, 14.75, 16.5, 14.75)
            ..lineTo(3.5, 14.75)
            ..quadraticBezierTo(2, 14.75, 2.9, 13.25)
            ..cubicTo(7, 10, 2.5, 5.6, 8.5, 4)
            ..close(),
          stroke,
        );
        canvas.drawArc(
          const Rect.fromLTWH(7.4, 12.25, 5.2, 5.4),
          0,
          3.141593,
          false,
          stroke,
        );
      case HomeGlyph.server:
        for (final y in [3.0, 11.0]) {
          box(2, y, 16, 6, 1.8);
          canvas.drawCircle(Offset(5, y + 3), .85, fill);
          line(12, y + 3, 15, y + 3);
        }
      case HomeGlyph.copy:
        box(2, 6, 12, 12, 2.25);
        canvas.drawPath(
          Path()
            ..moveTo(6, 3.6)
            ..quadraticBezierTo(6.2, 2, 8.2, 2)
            ..lineTo(15.75, 2)
            ..quadraticBezierTo(18, 2, 18, 4.25)
            ..lineTo(18, 11.8)
            ..quadraticBezierTo(18, 13.8, 16.4, 14),
          stroke,
        );
      case HomeGlyph.bookmark:
        canvas.drawPath(
          Path()
            ..moveTo(4, 17.6)
            ..lineTo(4, 4)
            ..quadraticBezierTo(4, 2, 6, 2)
            ..lineTo(14, 2)
            ..quadraticBezierTo(16, 2, 16, 4)
            ..lineTo(16, 17.6)
            ..lineTo(10, 14)
            ..close(),
          stroke,
        );
      case HomeGlyph.lan:
        box(6.5, 2, 7, 5, 1.2);
        box(1.5, 13, 6, 4.5, 1.2);
        box(12.5, 13, 6, 4.5, 1.2);
        line(10, 7, 10, 10);
        canvas.drawPath(
          Path()
            ..moveTo(4.5, 13)
            ..lineTo(4.5, 10)
            ..lineTo(15.5, 10)
            ..lineTo(15.5, 13),
          stroke,
        );
      case HomeGlyph.palette:
        canvas.drawPath(
          Path()
            ..moveTo(10, 18)
            ..cubicTo(5.4, 18, 2, 14.4, 2, 10)
            ..cubicTo(2, 5.5, 5.5, 2, 10, 2)
            ..cubicTo(14.8, 2, 18, 5.3, 18, 9.3)
            ..quadraticBezierTo(18, 13, 14, 13)
            ..lineTo(12.6, 13)
            ..cubicTo(9, 13, 14.5, 18, 10, 18)
            ..close(),
          stroke,
        );
        for (final p in const [
          Offset(5.5, 10),
          Offset(7.5, 6.3),
          Offset(11.5, 5.8),
          Offset(14.5, 8.75),
        ]) {
          canvas.drawCircle(p, 1.1, fill);
        }
      case HomeGlyph.clipboard:
        box(7, 1.75, 6, 3.75, 1.4);
        canvas.drawPath(
          Path()
            ..moveTo(7, 3.5)
            ..lineTo(5.5, 3.5)
            ..quadraticBezierTo(3.5, 3.5, 3.5, 5.5)
            ..lineTo(3.5, 16)
            ..quadraticBezierTo(3.5, 18, 5.5, 18)
            ..lineTo(14.5, 18)
            ..quadraticBezierTo(16.5, 18, 16.5, 16)
            ..lineTo(16.5, 5.5)
            ..quadraticBezierTo(16.5, 3.5, 14.5, 3.5)
            ..lineTo(13, 3.5),
          stroke,
        );
        canvas.drawPath(
          Path()
            ..moveTo(7, 11.5)
            ..lineTo(9, 13.5)
            ..lineTo(13, 9.5),
          stroke,
        );
      case HomeGlyph.trusted:
        canvas.drawCircle(const Offset(8, 5.75), 3.5, stroke);
        canvas.drawPath(
          Path()
            ..moveTo(1.75, 17)
            ..cubicTo(1.75, 12.25, 6, 10.4, 10, 11.65),
          stroke,
        );
        canvas.drawPath(
          Path()
            ..moveTo(11, 14.25)
            ..lineTo(13.5, 16.75)
            ..lineTo(18.5, 11.5),
          stroke,
        );
      default:
        throw StateError('Missing desktop artwork for $glyph');
    }
    canvas.restore();
  }

  @override
  bool shouldRepaint(_HomeLinePainter oldDelegate) =>
      oldDelegate.glyph != glyph || oldDelegate.color != color;
}

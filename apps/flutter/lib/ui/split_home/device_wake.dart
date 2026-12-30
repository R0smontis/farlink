import 'package:flutter/services.dart' show PlatformException;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:url_launcher/url_launcher.dart';

import '../../core/desktop_wake.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_dialog.dart';
import '../widgets/home_icon.dart';
import '../widgets/macos_dialog_button.dart';

const _blue = Color(0xff407fff);

/// The 88 pt artwork includes the shadow. Only the centre disk is a button,
/// so a click or scroll on the wallpaper never sends a magic packet.
class DeviceWakeButton extends StatefulWidget {
  const DeviceWakeButton({
    super.key,
    required this.seconds,
    required this.delivery,
    required this.onWake,
    required this.windows,
  });

  final int seconds;
  final WakeDelivery delivery;
  final VoidCallback onWake;
  final bool windows;

  @override
  State<DeviceWakeButton> createState() => _DeviceWakeButtonState();
}

class _DeviceWakeButtonState extends State<DeviceWakeButton> {
  bool _hovered = false;
  bool _pressed = false;

  @override
  Widget build(BuildContext context) {
    final waiting = widget.seconds > 0;
    final clock = '00:${widget.seconds.toString().padLeft(2, '0')}';
    final windows = widget.windows;
    final disk = windows ? 90.0 : 88.0;
    return Center(
      child: SizedBox.square(
        dimension: disk,
        child: Stack(
          clipBehavior: Clip.none,
          alignment: Alignment.center,
          children: [
            AnimatedScale(
              scale: waiting
                  ? 1
                  : _pressed
                  ? .96
                  : _hovered
                  ? 1.04
                  : 1,
              duration: MediaQuery.disableAnimationsOf(context)
                  ? Duration.zero
                  : const Duration(milliseconds: 100),
              child: Stack(
                alignment: Alignment.center,
                children: [
                  if (windows && !waiting)
                    Image.asset(
                      'assets/windows_icons/win_home_remote_boot_normal.png',
                      width: disk,
                      height: disk,
                      excludeFromSemantics: true,
                      errorBuilder: (_, _, _) => const Stack(
                        alignment: Alignment.center,
                        children: [
                          HomeIcon(HomeGlyph.wakeDisk, size: 88),
                          HomeIcon(
                            HomeGlyph.restartPreview,
                            size: 28,
                            width: 27,
                          ),
                        ],
                      ),
                    )
                  else ...[
                    const HomeIcon(HomeGlyph.wakeDisk, size: 88),
                    if (waiting) ...[
                      const _WakeRing(),
                      Text(
                        clock,
                        style: const TextStyle(
                          color: _blue,
                          fontSize: 14,
                          height: 1,
                          fontFeatures: [FontFeature.tabularFigures()],
                        ),
                      ),
                    ] else
                      const HomeIcon(
                        HomeGlyph.restartPreview,
                        size: 28,
                        width: 27,
                      ),
                  ],
                ],
              ),
            ),
            Semantics(
              button: true,
              enabled: !waiting,
              label: waiting ? '正在开机，剩余 ${widget.seconds} 秒' : '远程开机',
              child: MouseRegion(
                cursor: SystemMouseCursors.basic,
                onEnter: (_) => setState(() => _hovered = true),
                onExit: (_) => setState(() => _hovered = false),
                child: GestureDetector(
                  key: const ValueKey('device-wake-button'),
                  onTap: waiting ? null : widget.onWake,
                  onTapDown: waiting
                      ? null
                      : (_) => setState(() => _pressed = true),
                  onTapUp: waiting
                      ? null
                      : (_) => setState(() => _pressed = false),
                  onTapCancel: () => setState(() => _pressed = false),
                  child: Container(
                    width: 75,
                    height: 75,
                    decoration: const BoxDecoration(
                      shape: BoxShape.circle,
                      color: Color(0x00000000),
                    ),
                  ),
                ),
              ),
            ),
            if (waiting)
              Positioned(
                top: disk / 2 + 44,
                child: Container(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 10,
                    vertical: 2,
                  ),
                  decoration: BoxDecoration(
                    borderRadius: BorderRadius.circular(12),
                    color: const Color(0x66000000),
                  ),
                  child: Text(
                    switch (widget.delivery) {
                      WakeDelivery.lan => '已在本地广播',
                      WakeDelivery.router => '路由端已发送',
                      _ => '正在开机',
                    },
                    style: const TextStyle(
                      color: Color(0xffffffff),
                      fontSize: 12,
                      height: 16 / 12,
                      fontWeight: FontWeight.w500,
                    ),
                  ),
                ),
              ),
          ],
        ),
      ),
    );
  }
}

class _WakeRing extends StatefulWidget {
  const _WakeRing();

  @override
  State<_WakeRing> createState() => _WakeRingState();
}

class _WakeRingState extends State<_WakeRing>
    with SingleTickerProviderStateMixin {
  late final _turns = AnimationController(
    vsync: this,
    duration: const Duration(seconds: 1),
  );

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (MediaQuery.disableAnimationsOf(context)) {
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
  Widget build(BuildContext context) => RepaintBoundary(
    child: RotationTransition(
      turns: _turns,
      child: const HomeIcon(HomeGlyph.wakeLoading, size: 66),
    ),
  );
}

class WakeTroubleshooting extends StatelessWidget {
  const WakeTroubleshooting({
    super.key,
    required this.progress,
    required this.onDismiss,
    required this.onError,
  });

  final WakeProgress progress;
  final VoidCallback onDismiss;
  final VoidCallback onError;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final dark = ShadTheme.of(context).brightness == Brightness.dark;
    Widget link(String label, VoidCallback action) => Semantics(
      link: true,
      child: GestureDetector(
        onTap: action,
        child: Text(
          label,
          style: const TextStyle(color: _blue, fontWeight: FontWeight.w500),
        ),
      ),
    );
    return Container(
      key: const ValueKey('wake-troubleshooting'),
      margin: const EdgeInsets.only(bottom: 16),
      padding: const EdgeInsets.fromLTRB(16, 12, 13, 13),
      decoration: BoxDecoration(
        color: dark ? tokens.cardBg : const Color(0xfff9f9f9),
        border: Border.all(
          color: dark ? tokens.separator : const Color(0xffebebeb),
        ),
        borderRadius: BorderRadius.circular(5),
      ),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          const Padding(
            padding: EdgeInsets.only(top: 2),
            child: HomeIcon(HomeGlyph.wakeTip, size: 14),
          ),
          const SizedBox(width: 7),
          Expanded(
            child: DefaultTextStyle(
              style: TextStyle(
                fontSize: 12,
                height: 1.25,
                color: tokens.textSecondary,
              ),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    switch (progress.delivery) {
                      WakeDelivery.failed => '开机指令发送失败，请检查网络和设备绑定',
                      WakeDelivery.lan => '已在当前局域网广播，设备仍未上线',
                      WakeDelivery.router => '路由端已发送唤醒包，设备仍未上线',
                      WakeDelivery.pending => '无法开机，请排查以下原因',
                    },
                    style: TextStyle(
                      fontSize: 14,
                      color: tokens.textPrimary,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                  const SizedBox(height: 8),
                  Text(switch (progress.delivery) {
                    WakeDelivery.lan =>
                      '本地广播只能到达当前局域网。跨网络开机时，请检查目标路由是否在线，并在 LuCI 核对这张网卡的远程开机账号。',
                    WakeDelivery.failed =>
                      '1. 检查路由连接和当前账号的远程开机授权。\n2. 核对目标电脑的有线网卡 MAC 地址。',
                    _ => '1. 网卡未正确设置相关唤醒选项。\n2. 主板 BIOS 未开启 Wake On LAN。',
                  }),
                  Wrap(
                    crossAxisAlignment: WrapCrossAlignment.center,
                    children: [
                      const Text('若问题未解决，可 '),
                      link('查看教程', () => _guide(context)),
                      const Text(' 或 '),
                      link('反馈问题', _feedback),
                      const Text('。'),
                    ],
                  ),
                ],
              ),
            ),
          ),
          Semantics(
            label: '关闭开机提示',
            button: true,
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: onDismiss,
              child: SizedBox.square(
                dimension: 24,
                child: Icon(
                  LucideIcons.x,
                  size: 16,
                  color: tokens.textSecondary,
                ),
              ),
            ),
          ),
        ],
      ),
    );
  }

  Future<void> _feedback() async {
    try {
      if (await launchUrl(
        Uri.parse('https://github.com/R0smontis/farlink/issues'),
        mode: LaunchMode.externalApplication,
      )) {
        return;
      }
    } on PlatformException {
      // No registered browser.
    }
    onError();
  }

  void _guide(BuildContext context) {
    showHomeDialog<void>(
      context: context,
      builder: (context) => ShadDialog(
        title: const Text('远程开机排查'),
        actions: [
          MacDialogButton(
            '完成',
            () => Navigator.of(context).pop(),
            primary: true,
          ),
        ],
        child: const Text(
          '1. 保留电脑供电并连接有线网络。关机后请确认网口仍有供电。\n\n'
          '2. 在 BIOS 中开启 Wake On LAN 或 PCI-E 设备唤醒。Windows 设备管理器中，'
          '为有线网卡开启魔术包唤醒，并允许此设备唤醒计算机。\n\n'
          '3. 跨网络开机时，请在 LuCI 的「服务 → Farlink」中核对目标路由状态和有线 MAC。'
          '如果使用其他账号，还需确认该网卡的远程开机账号显示「已生效」。\n\n'
          '4. 如果电脑已经开机，请确认 Farlink 随系统启动且网络连接正常。',
        ),
      ),
    );
  }
}

part of 'mobile_control_overlay.dart';

const _androidRailWidth = 72.0;
const _androidPanelWidth = 274.0;
const _androidPanelBg = Color(0xeb24252b);
const _androidCardBg = Color(0xee606168);
const _androidWhite = Color(0xfffafafa);
const _androidMuted = Color(0xb3ffffff);

class _AndroidControlIcon extends StatelessWidget {
  const _AndroidControlIcon(this.icon, {this.color = _androidWhite});
  final IconData icon;
  final Color color;
  @override
  Widget build(BuildContext context) {
    final name = switch (icon) {
      LucideIcons.slidersHorizontal => 'control_center_24',
      LucideIcons.keyboard => 'keyboard_24',
      LucideIcons.monitor => 'desktop_24',
      LucideIcons.panelsTopLeft => 'expand_windows_24',
      LucideIcons.logOut => 'exit_remote_24',
      LucideIcons.rotateCw => 'rotation',
      LucideIcons.volume2 => 'audio_on_24',
      LucideIcons.volumeX => 'audio_off_24',
      LucideIcons.eye => 'view_only_24',
      LucideIcons.monitorPlay => 'display_24',
      LucideIcons.activity => 'network_24',
      LucideIcons.shield => 'safety_24',
      LucideIcons.layoutGrid => 'more_24',
      LucideIcons.mouse => 'mouse',
      _ => null,
    };
    return name == null
        ? Icon(icon, size: 20, color: color)
        : AndroidIcon('toolbar_$name', color: color);
  }
}

/// The quiet handle and the expanded rail share one hit target for Operations.
/// Only the visible controls intercept touches over the remote desktop.
class _AndroidRail extends StatefulWidget {
  const _AndroidRail({
    required this.open,
    required this.onOpen,
    required this.onKeyboard,
    required this.onDesktop,
    required this.onWindows,
    this.onResetZoom,
  });
  final bool open;
  final VoidCallback onOpen;
  final VoidCallback? onKeyboard, onDesktop, onWindows;
  final VoidCallback? onResetZoom;

  @override
  State<_AndroidRail> createState() => _AndroidRailState();
}

class _AndroidRailState extends State<_AndroidRail> {
  Timer? _idle;
  bool _quiet = false;

  void _arm() {
    _idle?.cancel();
    if (widget.open) return;
    _idle = Timer(
      const Duration(seconds: 3),
      () => setState(() => _quiet = true),
    );
  }

  @override
  void initState() {
    super.initState();
    _arm();
  }

  @override
  void didUpdateWidget(_AndroidRail oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.open != widget.open) {
      _quiet = false;
      _arm();
    }
  }

  @override
  void dispose() {
    _idle?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    const operationIcon = LucideIcons.slidersHorizontal;
    if (_quiet && !widget.open) {
      return Align(
        alignment: Alignment.topCenter,
        child: Padding(
          padding: const EdgeInsets.only(top: 20),
          child: Semantics(
            button: true,
            label: '操作',
            child: GestureDetector(
              key: const ValueKey('android-control-handle'),
              behavior: HitTestBehavior.opaque,
              onTap: widget.onOpen,
              child: Container(
                width: 44,
                height: 44,
                alignment: Alignment.center,
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  color: const Color(0x9927272b),
                  border: Border.all(color: const Color(0x33ffffff)),
                ),
                child: const _AndroidControlIcon(
                  operationIcon,
                  color: _androidMuted,
                ),
              ),
            ),
          ),
        ),
      );
    }
    Widget item(IconData icon, String name, VoidCallback? onTap) {
      final color = onTap == null ? const Color(0x66ffffff) : _androidWhite;
      return Expanded(
        child: Semantics(
          button: true,
          enabled: onTap != null,
          child: GestureDetector(
            behavior: HitTestBehavior.opaque,
            onTap: onTap,
            child: Center(
              child: Padding(
                padding: const EdgeInsets.symmetric(horizontal: 6),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    _AndroidControlIcon(icon, color: color),
                    const SizedBox(height: 4),
                    Text(
                      name,
                      textAlign: TextAlign.center,
                      maxLines: 2,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(fontSize: 10, height: 1.3, color: color),
                    ),
                  ],
                ),
              ),
            ),
          ),
        ),
      );
    }

    return Listener(
      onPointerDown: (_) => _idle?.cancel(),
      onPointerUp: (_) => _arm(),
      onPointerCancel: (_) => _arm(),
      child: ColoredBox(
        color: const Color(0x99000000),
        child: LayoutBuilder(
          builder: (context, box) {
            final content = Column(
              children: [
                item(operationIcon, '操作', widget.onOpen),
                item(LucideIcons.keyboard, '键盘', widget.onKeyboard),
                item(LucideIcons.monitor, '显示桌面', widget.onDesktop),
                if (widget.onResetZoom != null)
                  item(LucideIcons.minimize2, '重置缩放', widget.onResetZoom),
                item(LucideIcons.panelsTopLeft, '展开所有窗口', widget.onWindows),
              ],
            );
            final minHeight =
                content.children.length *
                (30 + MediaQuery.textScalerOf(context).scale(26));
            if (box.maxHeight >= minHeight) return content;
            return SingleChildScrollView(
              child: SizedBox(height: minHeight, child: content),
            );
          },
        ),
      ),
    );
  }
}

class _AndroidOperations extends StatelessWidget {
  const _AndroidOperations({
    required this.session,
    required this.accent,
    required this.ctrl,
    required this.onDisconnect,
    required this.onPage,
    required this.trackpad,
    required this.changeTrackpad,
    required this.virtualMouse,
    required this.changeMouse,
    required this.canPrivacy,
    required this.network,
    required this.quality,
  });

  final RemoteSessionState session;
  final Color accent;
  final FarlinkController ctrl;
  final VoidCallback onDisconnect;
  final ValueChanged<_MobilePanelPage> onPage;
  final bool trackpad, virtualMouse, canPrivacy;
  final ValueChanged<bool> changeTrackpad;
  final ValueChanged<bool>? changeMouse;
  final String network, quality;

  Widget _action(
    IconData icon,
    String title,
    VoidCallback? onTap, {
    bool selected = false,
  }) {
    return Expanded(
      child: Semantics(
        button: true,
        enabled: onTap != null,
        selected: selected,
        child: GestureDetector(
          onTap: onTap,
          behavior: HitTestBehavior.opaque,
          child: Container(
            constraints: const BoxConstraints(minHeight: 54),
            decoration: BoxDecoration(
              color: selected ? accent : _androidCardBg,
              borderRadius: BorderRadius.circular(10),
            ),
            child: Opacity(
              opacity: onTap == null ? .52 : 1,
              child: Column(
                mainAxisSize: MainAxisSize.min,
                mainAxisAlignment: MainAxisAlignment.center,
                children: [
                  _AndroidControlIcon(icon),
                  const SizedBox(height: 3),
                  Text(
                    title,
                    textAlign: TextAlign.center,
                    style: const TextStyle(
                      fontSize: 10,
                      height: 1.2,
                      color: _androidWhite,
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      ),
    );
  }

  Widget _choice(bool mouse, String label) {
    final selected = trackpad == mouse;
    return Expanded(
      child: Semantics(
        button: true,
        selected: selected,
        child: GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: () => changeTrackpad(mouse),
          child: Container(
            alignment: Alignment.center,
            constraints: const BoxConstraints(minHeight: 40),
            decoration: BoxDecoration(
              color: selected ? accent : null,
              borderRadius: BorderRadius.circular(5),
            ),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              children: [
                const SizedBox(height: 6),
                Text(
                  label,
                  style: TextStyle(
                    color: selected ? _androidWhite : _androidMuted,
                    fontSize: 12,
                    height: 1.3,
                  ),
                ),
                const SizedBox(height: 4),
                Container(
                  height: 2,
                  width: 7,
                  color: selected ? _androidWhite : null,
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }

  Widget _toggle(bool value, ValueChanged<bool>? changed) => ShadSwitch(
    value: value,
    onChanged: changed,
    height: 20,
    width: 32,
    margin: 2,
    checkedTrackColor: accent,
    uncheckedTrackColor: const Color(0xff494b52),
    thumbColor: _androidWhite,
  );

  Widget _row(
    IconData icon,
    String title, {
    VoidCallback? onTap,
    String? value,
    Widget? toggle,
  }) {
    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTap: onTap,
      child: Container(
        constraints: const BoxConstraints(minHeight: 48),
        padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 5),
        child: Row(
          children: [
            _AndroidControlIcon(icon),
            const SizedBox(width: 10),
            Expanded(
              child: Text(
                title,
                style: const TextStyle(fontSize: 13, color: _androidWhite),
              ),
            ),
            if (toggle != null)
              toggle
            else ...[
              if (value != null)
                ConstrainedBox(
                  constraints: const BoxConstraints(maxWidth: 78),
                  child: Text(
                    value,
                    overflow: TextOverflow.ellipsis,
                    maxLines: 1,
                    style: const TextStyle(fontSize: 11, color: _androidMuted),
                  ),
                ),
              const SizedBox(width: 5),
              const Icon(
                LucideIcons.chevronRight,
                color: _androidMuted,
                size: 14,
              ),
            ],
          ],
        ),
      ),
    );
  }

  Widget _group(List<Widget> rows) => DecoratedBox(
    decoration: BoxDecoration(
      color: _androidCardBg,
      borderRadius: BorderRadius.circular(8),
    ),
    child: Column(
      children: [
        for (final (i, row) in rows.indexed) ...[
          if (i > 0)
            Container(
              height: .7,
              color: const Color(0x1fffffff),
              margin: const EdgeInsets.symmetric(horizontal: 12),
            ),
          row,
        ],
      ],
    ),
  );

  @override
  Widget build(BuildContext context) {
    final audio = !session.audioMuted;
    final locked = session.watchOnly || session.viewOnlyLocked;
    final landscape =
        MediaQuery.orientationOf(context) == Orientation.landscape;
    return SingleChildScrollView(
      padding: const EdgeInsets.fromLTRB(16, 14, 16, 20),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              const Icon(LucideIcons.monitor, size: 13, color: _androidMuted),
              const SizedBox(width: 5),
              Expanded(
                child: Text(
                  session.displayName,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: const TextStyle(color: _androidMuted, fontSize: 11),
                ),
              ),
            ],
          ),
          const SizedBox(height: 10),
          Row(
            children: [
              _action(LucideIcons.logOut, '退出远控', onDisconnect),
              const SizedBox(width: 7),
              _action(LucideIcons.rotateCw, '旋转屏幕', () {
                unawaited(
                  SystemChrome.setPreferredOrientations(
                    landscape
                        ? const [DeviceOrientation.portraitUp]
                        : const [
                            DeviceOrientation.landscapeLeft,
                            DeviceOrientation.landscapeRight,
                          ],
                  ),
                );
              }),
              const SizedBox(width: 7),
              _action(
                audio ? LucideIcons.volume2 : LucideIcons.volumeX,
                '声音',
                () => ctrl.setAudioMuted(audio),
                selected: audio,
              ),
              const SizedBox(width: 7),
              _action(
                LucideIcons.eye,
                '仅观看',
                session.viewOnlyLocked
                    ? null
                    : () => ctrl.setWatchOnly(!session.watchOnly),
                selected: session.watchOnly,
              ),
            ],
          ),
          const SizedBox(height: 12),
          const Text(
            '操作方式',
            style: TextStyle(color: _androidMuted, fontSize: 12),
          ),
          const SizedBox(height: 6),
          _group([
            Padding(
              padding: const EdgeInsets.all(4),
              child: DecoratedBox(
                decoration: BoxDecoration(
                  color: const Color(0xff33353c),
                  borderRadius: BorderRadius.circular(5),
                ),
                child: Row(
                  children: [_choice(false, '屏幕触控'), _choice(true, '鼠标指针')],
                ),
              ),
            ),
            if (!locked && changeMouse != null)
              _row(
                LucideIcons.mouse,
                trackpad ? '显示鼠标按键' : '虚拟鼠标',
                onTap: () => changeMouse!(!virtualMouse),
                toggle: _toggle(virtualMouse, changeMouse),
              ),
          ]),
          const SizedBox(height: 12),
          _group([
            _row(
              LucideIcons.monitorPlay,
              '显示与画质',
              value: quality,
              onTap: () => onPage(_MobilePanelPage.display),
            ),
            _row(
              LucideIcons.activity,
              '网络状态',
              value: network,
              onTap: () => onPage(_MobilePanelPage.network),
            ),
            if (canPrivacy)
              _row(
                LucideIcons.shield,
                '隐私屏',
                toggle: _toggle(session.privacyActive, ctrl.setPrivacyScreen),
              ),
            _row(
              LucideIcons.layoutGrid,
              '更多工具',
              onTap: () => onPage(_MobilePanelPage.more),
            ),
          ]),
          const SizedBox(height: 12),
          Text(
            trackpad
                ? '单指移动指针，轻点左键，双指轻点右键。双指滑动滚动，捏合缩放。'
                : '轻点屏幕定位，长按拖动。双指轻点右键，滑动滚动，捏合缩放。',
            style: const TextStyle(
              color: _androidMuted,
              fontSize: 11,
              height: 1.45,
            ),
          ),
        ],
      ),
    );
  }
}

/// A custom cap changes only the rate, retaining the selected capture size.
/// The session stays on the last acknowledged setting until the host replies.
class _MobileQuality extends StatefulWidget {
  const _MobileQuality({
    super.key,
    required this.session,
    required this.ctrl,
    required this.accent,
  });
  final RemoteSessionState session;
  final FarlinkController ctrl;
  final Color accent;

  @override
  State<_MobileQuality> createState() => _MobileQualityState();
}

class _MobileQualityState extends State<_MobileQuality> {
  int? draft;
  late final _rate = ShadSliderController(initialValue: cap.toDouble());
  @override
  void dispose() {
    _rate.dispose();
    super.dispose();
  }

  void _edit(int next) {
    final chosen = next.clamp(1, session.maxCustomBitrateMbps);
    _rate.value = chosen.toDouble();
    setState(() => draft = chosen);
  }

  RemoteSessionState get session => widget.session;
  int get preset => session.qualityPreset.clamp(0, 4);
  int get cap => session.customBitrateEnabled
      ? session.customBitrateMbps
      : presetBitrates[preset] ~/ 1000000;
  bool get editable => session.maxCustomBitrateMbps > 0;

  @override
  void didUpdateWidget(_MobileQuality oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (session.customBitrateEnabled && session.customBitrateMbps == draft) {
      draft = null;
    }
    if (draft == null && session.customBitrateEnabled) {
      _rate.value = cap.toDouble();
    }
  }

  Widget _segments(
    List<(String, String?)> labels,
    int selected,
    ValueChanged<int> select,
  ) {
    return DecoratedBox(
      decoration: BoxDecoration(
        color: const Color(0xff33353c),
        borderRadius: BorderRadius.circular(5),
      ),
      child: Row(
        children: [
          for (final (i, (name, sub)) in labels.indexed)
            Expanded(
              child: Semantics(
                button: true,
                selected: selected == i,
                child: GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onTap: session.supportsVideoSettings ? () => select(i) : null,
                  child: Container(
                    alignment: Alignment.center,
                    constraints: const BoxConstraints(minHeight: 40),
                    padding: const EdgeInsets.symmetric(
                      horizontal: 2,
                      vertical: 4,
                    ),
                    decoration: BoxDecoration(
                      color: selected == i ? widget.accent : null,
                      borderRadius: BorderRadius.circular(5),
                    ),
                    child: FittedBox(
                      fit: BoxFit.scaleDown,
                      child: Column(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          Text(
                            name,
                            style: TextStyle(
                              fontSize: 12,
                              height: 1.25,
                              color: selected == i
                                  ? _androidWhite
                                  : _androidMuted,
                            ),
                          ),
                          if (sub != null)
                            Text(
                              sub,
                              style: const TextStyle(
                                fontSize: 10,
                                height: 1.1,
                                color: _androidMuted,
                              ),
                            ),
                          Container(
                            width: 7,
                            height: 2,
                            margin: const EdgeInsets.only(top: 2),
                            color: selected == i ? _androidWhite : null,
                          ),
                        ],
                      ),
                    ),
                  ),
                ),
              ),
            ),
        ],
      ),
    );
  }

  Widget _card(List<Widget> children) => Container(
    padding: const EdgeInsets.all(4),
    decoration: BoxDecoration(
      color: _androidCardBg,
      borderRadius: BorderRadius.circular(8),
    ),
    child: Column(children: children),
  );

  Widget _editor(int value) {
    final maximum = session.maxCustomBitrateMbps;
    Widget step(int delta) => Semantics(
      button: true,
      label: delta < 0 ? '降低 1 Mbps' : '提高 1 Mbps',
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: () => _edit(value + delta),
        child: SizedBox(
          width: 34,
          height: 38,
          child: Icon(
            delta < 0 ? LucideIcons.minus : LucideIcons.plus,
            size: 15,
            color: _androidWhite,
          ),
        ),
      ),
    );
    final changed =
        draft != null && (!session.customBitrateEnabled || draft != cap);
    return Column(
      children: [
        Row(
          children: [
            step(-1),
            Expanded(
              child: ShadSlider(
                controller: _rate,
                min: 1,
                max: maximum.toDouble(),
                divisions: maximum - 1,
                activeTrackColor: widget.accent,
                thumbRadius: 6,
                onChanged: (v) => _edit(v.round()),
              ),
            ),
            step(1),
          ],
        ),
        Row(
          children: [
            const SizedBox(width: 8),
            Expanded(
              child: Text(
                '$value Mbps',
                style: const TextStyle(fontSize: 14, color: _androidWhite),
              ),
            ),
            Semantics(
              button: true,
              enabled: changed,
              child: GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: changed
                    ? () => widget.ctrl.setSessionQuality(
                        bitrateCapBps: value * 1000000,
                        customBitrate: true,
                      )
                    : null,
                child: Container(
                  padding: const EdgeInsets.symmetric(
                    vertical: 8,
                    horizontal: 16,
                  ),
                  decoration: BoxDecoration(
                    borderRadius: BorderRadius.circular(6),
                    color: changed ? widget.accent : const Color(0xff4c4e55),
                  ),
                  child: Text(
                    '应用',
                    style: TextStyle(
                      fontSize: 12,
                      color: changed ? _androidWhite : _androidMuted,
                    ),
                  ),
                ),
              ),
            ),
          ],
        ),
      ],
    );
  }

  @override
  Widget build(BuildContext context) {
    final high = session.supportsHighFps || session.maxFps > 60;
    final rates = routeFrameRates
        .where((v) => v <= 60 || (high && v <= session.maxFps))
        .toList();
    final custom = editable && (draft != null || session.customBitrateEnabled);
    final value = draft ?? cap;
    final names = presetNames.reversed;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        const Text(
          '帧率与画面',
          style: TextStyle(fontSize: 12, color: _androidMuted),
        ),
        const SizedBox(height: 6),
        _card([
          _segments(
            [for (final f in rates) (high ? '$f' : '$f FPS', null)],
            rates.indexOf(session.targetFps),
            (i) => widget.ctrl.setSessionQuality(targetFps: rates[i]),
          ),
        ]),
        const SizedBox(height: 12),
        _card([
          if (editable) ...[
            _segments(const [('预设画质', null), ('自定义码率', null)], custom ? 1 : 0, (
              i,
            ) {
              if (i == 0) {
                setState(() => draft = null);
                if (session.customBitrateEnabled) {
                  widget.ctrl.setSessionQuality(
                    qualityPreset: preset,
                    customBitrate: false,
                  );
                }
              } else if (!custom) {
                _edit(session.customBitrateMbps);
              }
            }),
            const SizedBox(height: 7),
          ],
          if (custom) ...[
            _editor(value),
            if (session.supportsResolutionCap) ...[
              const SizedBox(height: 6),
              Row(children: [
                const Expanded(child: Text('分辨率上限', style: TextStyle(fontSize: 12, color: _androidMuted))),
                GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onTap: () async {
                    final ctrl = widget.ctrl;
                    final epoch = ctrl.sessionEpoch;
                    final selected = await chooseVideoSize(context,
                        (session.customWidth, session.customHeight));
                    if (!mounted || !ctrl.mounted || ctrl.sessionEpoch != epoch || selected == null) return;
                    ctrl.setSessionResolution(selected, mbps: value);
                  },
                  child: Padding(
                    padding: const EdgeInsets.symmetric(vertical: 8),
                    child: Text(customVideoSizes.containsKey((session.customWidth, session.customHeight))
                        ? '自定义…' : videoSizeLabel((session.customWidth, session.customHeight)),
                        style: const TextStyle(color: _androidWhite, fontSize: 12)),
                  ),
                ),
              ]),
              const SizedBox(height: 6),
              _segments([for (final label in customVideoSizes.values) (label, null)],
                customVideoSizes.keys.toList().indexOf((session.customWidth, session.customHeight)),
                (i) => widget.ctrl.setSessionResolution(customVideoSizes.keys.elementAt(i), mbps: value)),
            ],
          ] else
            _segments(
              [
                for (final (i, title) in names.indexed)
                  (title, '${presetBitrates[4 - i] ~/ 1000000}M'),
              ],
              4 - preset,
              (i) => widget.ctrl.setSessionQuality(
                qualityPreset: 4 - i,
                customBitrate: false,
              ),
            ),
        ]),
        const SizedBox(height: 6),
        Text(
          '按码率上限估算约 ${(value * 7.5).round()} MB/分钟',
          style: const TextStyle(fontSize: 11, color: _androidMuted),
        ),
        const SizedBox(height: 14),
      ],
    );
  }
}

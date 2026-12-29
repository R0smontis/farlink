part of 'mobile_home_shell.dart';

class _AndroidDevice extends ConsumerStatefulWidget {
  const _AndroidDevice({
    super.key,
    required this.device,
    required this.actions,
    required this.onBack,
  });
  final DeviceEntry device;
  final MobileHomeShell actions;
  final VoidCallback onBack;
  @override
  ConsumerState<_AndroidDevice> createState() => _AndroidDeviceState();
}

const _phoneTools = [
  DeviceTool.shutdown,
  DeviceTool.wake,
  DeviceTool.reboot,
  DeviceTool.files,
  DeviceTool.watch,
  DeviceTool.copy,
];

class _AndroidDeviceState extends ConsumerState<_AndroidDevice> {
  final _menuAnchor = GlobalKey();

  List<DeviceTool> _order(FarlinkController ctrl) => [
    ...{
      for (final key in ctrl.androidShortcuts)
        for (final tool in _phoneTools)
          if (tool.name == key) tool,
      ..._phoneTools,
    },
  ];

  Future<void> _more(
    List<DeviceTool> order,
    Map<DeviceTool, VoidCallback?> actions,
  ) async {
    final selected = await Navigator.of(context).push<DeviceTool>(
      MobileSecondaryPageRoute(
        builder: (_) => _AndroidTools(
          order: order,
          enabled: actions,
          save: (items) {
            if (!mounted) return;
            ref.read(farlinkControllerProvider.notifier).saveAndroidShortcuts([
              for (final tool in items) tool.name,
            ]);
            setState(() {});
          },
        ),
      ),
    );
    if (!mounted || selected == null) return;
    // Connection state can change while the sheet is open.
    _actions(ref.read(farlinkControllerProvider.notifier))[selected]?.call();
  }

  Map<DeviceTool, VoidCallback?> _actions(FarlinkController ctrl) {
    final d = widget.device;
    final h = widget.actions;
    return DeviceTool.actions(
      online: _available(d),
      powerSupported: DeviceTool.canPower(ctrl.sessionForDevice(d)),
      canWake: !_available(d) && ctrl.canWakeDevice(d),
      device: d,
      onShutdown: h.onShutdown == null ? null : () => h.onShutdown!(d),
      onReboot: h.onReboot == null ? null : () => h.onReboot!(d),
      onWatch: () => h.onConnectDevice(d, viewOnly: true),
      onFiles: () => h.onFileTransfer(d),
      onPorts: () => h.onPortForward(d),
      onWake: () => ctrl.wakeDevice(d.wakeMac, deviceId: d.id),
      onCopy: () {
        Clipboard.setData(ClipboardData(text: d.lan ? d.endpoint : d.id));
        ctrl.emitToast('已复制设备地址');
      },
    );
  }

  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final d = widget.device;
    final h = widget.actions;
    final quick =
        ref.watch(
          farlinkControllerProvider.select((v) => v.quickLaunchByDevice[d.id]),
        ) ??
        const <QuickLaunchItem>[];
    final online = _available(d);
    final tools = _actions(ctrl);
    final order = _order(ctrl);
    return ColoredBox(
      color: s.canvas,
      child: Column(
        children: [
          SizedBox(
            height: 64,
            child: Row(
              children: [
                AndroidBack(onTap: widget.onBack),
                const SizedBox(width: 6),
                _AndroidStatus(large: true, online: online),
                const SizedBox(width: 11),
                Flexible(
                  child: Text(
                    _deviceName(d),
                    style: s.text(22, weight: FontWeight.w600),
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                  ),
                ),
                Semantics(
                  label: '设备菜单',
                  button: true,
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    key: _menuAnchor,
                    onTap: _showMenu,
                    child: SizedBox(
                      width: 40,
                      height: 48,
                      child: Align(
                        alignment: const Alignment(-.4, 0),
                        child: AndroidGlyph(
                          HomeGlyph.titleMore,
                          size: 20,
                          color: s.title,
                        ),
                      ),
                    ),
                  ),
                ),
              ],
            ),
          ),
          Expanded(
            child: ListView(
              padding: const EdgeInsets.fromLTRB(16, 4, 16, 24),
              children: [
                DeviceControlPanel(key: ValueKey(d.id), device: d, mobile: true),
                ClipRRect(
                  borderRadius: AndroidStyle.radius,
                  child: ColoredBox(
                    color: s.surface,
                    child: Column(
                      children: [
                        GestureDetector(
                          behavior: HitTestBehavior.opaque,
                          onTap: online
                              ? () => h.onConnectDevice(d, viewOnly: false)
                              : tools[DeviceTool.wake],
                          child: ConstrainedBox(
                            constraints: const BoxConstraints(maxHeight: 320),
                            child: AspectRatio(
                              aspectRatio: 1.74,
                              child: Stack(
                                fit: StackFit.expand,
                                children: [
                                  _AndroidPreview(d),
                                  const DecoratedBox(
                                    decoration: BoxDecoration(
                                      gradient: LinearGradient(
                                        begin: Alignment.topCenter,
                                        end: Alignment.bottomCenter,
                                        stops: [0, .68, 1],
                                        colors: [
                                          Color(0x00000000),
                                          Color(0x00000000),
                                          Color(0xe6000000),
                                        ],
                                      ),
                                    ),
                                  ),
                                  Positioned(
                                    left: 0,
                                    right: 0,
                                    bottom: 26,
                                    child: Row(
                                      mainAxisAlignment:
                                          MainAxisAlignment.center,
                                      children: [
                                        Text(
                                          online
                                              ? '进入桌面'
                                              : tools[DeviceTool.wake] != null
                                              ? '远程开机'
                                              : '设备离线',
                                          style: s.text(
                                            15,
                                            color: const Color(0xffffffff),
                                          ),
                                        ),
                                        if (online ||
                                            tools[DeviceTool.wake] != null) ...[
                                          const SizedBox(width: 4),
                                          const Icon(
                                            LucideIcons.chevronRight,
                                            size: 15,
                                            color: Color(0xffffffff),
                                          ),
                                        ],
                                      ],
                                    ),
                                  ),
                                ],
                              ),
                            ),
                          ),
                        ),
                        IntrinsicHeight(
                          child: Row(
                            children: [
                              for (final tool in order.take(3)) ...[
                                _shortcut(
                                  s,
                                  tool.icon,
                                  tool.label,
                                  tools[tool],
                                ),
                                Container(
                                  width: 1,
                                  margin: const EdgeInsets.symmetric(
                                    vertical: 10,
                                  ),
                                  color: s.line,
                                ),
                              ],
                              _shortcut(
                                s,
                                HomeGlyph.tools,
                                '更多',
                                () => _more(order, tools),
                              ),
                            ],
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
                Padding(
                  padding: const EdgeInsets.fromLTRB(4, 30, 0, 20),
                  child: Text(
                    '快速启动',
                    style: s.text(16, weight: FontWeight.w600),
                  ),
                ),
                _AndroidQuickGrid(
                  items: quick,
                  onAdd: () => h.onAddQuickLaunch(d),
                  onRemove: (id) => ctrl.removeQuickLaunch(d.id, id),
                  onLaunch: online && h.onLaunchQuickItem != null
                      ? (item) => h.onLaunchQuickItem!(d, item)
                      : null,
                ),
              ],
            ),
          ),
        ],
      ),
    );
  }

  void _showMenu() {
    final button = _menuAnchor.currentContext?.findRenderObject() as RenderBox?;
    if (button == null || !button.hasSize) return;
    final origin = button.localToGlobal(
      Offset(button.size.width * .35, button.size.height),
    );
    final s = AndroidStyle.of(context);
    final d = widget.device;
    final h = widget.actions;
    showGeneralDialog<void>(
      context: context,
      barrierDismissible: true,
      barrierLabel: '关闭设备菜单',
      barrierColor: const Color(0x00000000),
      transitionDuration: const Duration(milliseconds: 120),
      pageBuilder: (dialog, _, _) {
        final mq = MediaQuery.of(dialog);
        const width = 172.0;
        final left = (origin.dx - width / 2).clamp(
          12.0,
          math.max(12.0, mq.size.width - width - 12),
        );
        return Stack(
          children: [
            Positioned(
              left: left.toDouble(),
              top: origin.dy - 15,
              width: width,
              child: DecoratedBox(
                decoration: BoxDecoration(
                  color: s.surface,
                  borderRadius: AndroidStyle.radius,
                  boxShadow: const [
                    BoxShadow(
                      color: Color(0x24000000),
                      blurRadius: 12,
                      offset: Offset(0, 3),
                    ),
                  ],
                ),
                child: AndroidGroup(
                  children: [
                    AndroidRow(
                      '设备详情',
                      leading: Icon(LucideIcons.info, color: s.title, size: 19),
                      trailing: const SizedBox.shrink(),
                      onTap: () {
                        Navigator.of(dialog).pop();
                        h.onShowDeviceInfo(d, false);
                      },
                    ),
                    if (h.onDevicePreferences != null)
                      AndroidRow(
                        '偏好设置',
                        leading: Icon(
                          LucideIcons.slidersHorizontal,
                          color: s.title,
                          size: 19,
                        ),
                        trailing: const SizedBox.shrink(),
                        onTap: () {
                          Navigator.of(dialog).pop();
                          h.onDevicePreferences!(d);
                        },
                      ),
                  ],
                ),
              ),
            ),
          ],
        );
      },
    );
  }

  Widget _shortcut(
    AndroidStyle s,
    HomeGlyph glyph,
    String label,
    VoidCallback? action,
  ) {
    final color = action == null ? s.icon : s.title;
    return Expanded(
      child: Semantics(
        button: true,
        enabled: action != null,
        child: GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: action,
          child: Container(
            constraints: const BoxConstraints(minHeight: 65),
            padding: const EdgeInsets.symmetric(vertical: 10, horizontal: 2),
            child: Column(
              mainAxisAlignment: MainAxisAlignment.center,
              mainAxisSize: MainAxisSize.min,
              children: [
                AndroidGlyph(glyph, size: 20, color: color),
                const SizedBox(height: 3),
                Text(
                  label,
                  style: s.text(12, color: color),
                  textAlign: TextAlign.center,
                  maxLines: 2,
                  overflow: TextOverflow.ellipsis,
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class _AndroidTools extends StatefulWidget {
  const _AndroidTools({
    required this.order,
    required this.enabled,
    required this.save,
  });
  final List<DeviceTool> order;
  final Map<DeviceTool, VoidCallback?> enabled;
  final ValueChanged<List<DeviceTool>> save;
  @override
  State<_AndroidTools> createState() => _AndroidToolsState();
}

class _AndroidToolsState extends State<_AndroidTools> {
  late final items = [...widget.order];
  bool editing = false;
  void move(int from, int to) =>
      setState(() => items.insert(to, items.removeAt(from)));
  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    Widget shift(int i, int offset) {
      final target = i + offset;
      final active = target >= 0 && target < items.length;
      return Semantics(
        button: true,
        label: offset < 0 ? '上移' : '下移',
        child: GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: active ? () => move(i, target) : null,
          child: SizedBox(
            width: 40,
            height: 40,
            child: Icon(
              offset < 0 ? LucideIcons.arrowUp : LucideIcons.arrowDown,
              size: 18,
              color: active ? s.blue : s.icon,
            ),
          ),
        ),
      );
    }

    return ColoredBox(
      color: s.canvas,
      child: SafeArea(
        child: Column(
          children: [
            AndroidPageHeader(
              '更多工具',
              onBack: () => Navigator.of(context).pop(),
              action: _AndroidLink(editing ? '完成' : '调整顺序', () {
                if (editing) widget.save(List.unmodifiable(items));
                setState(() => editing = !editing);
              }),
            ),
            Expanded(
              child: ListView(
                padding: const EdgeInsets.fromLTRB(16, 4, 16, 20),
                children: [
                  if (editing)
                    Padding(
                      padding: const EdgeInsets.only(bottom: 10),
                      child: Text(
                        '前三项显示在设备页',
                        style: s.text(13, color: s.secondary),
                      ),
                    ),
                  AndroidGroup(
                    indent: 54,
                    shadedRows: 3,
                    children: [
                      for (final (i, tool) in items.indexed)
                        AndroidRow(
                          tool.label,
                          emphasized: i < 3,
                          leading: SizedBox(
                            width: 28,
                            child: Center(
                              child: AndroidGlyph(
                                tool.listIcon ?? tool.icon,
                                size: tool == DeviceTool.copy ? 21 : 28,
                                color: s.title,
                              ),
                            ),
                          ),
                          trailing: editing
                              ? Row(
                                  mainAxisSize: MainAxisSize.min,
                                  children: [shift(i, -1), shift(i, 1)],
                                )
                              : null,
                          editing: editing,
                          onTap: editing || widget.enabled[tool] == null
                              ? null
                              : () => Navigator.of(context).pop(tool),
                        ),
                    ],
                  ),
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class _AndroidQuickGrid extends StatelessWidget {
  const _AndroidQuickGrid({
    required this.items,
    required this.onAdd,
    required this.onLaunch,
    required this.onRemove,
  });
  final List<QuickLaunchItem> items;
  final VoidCallback onAdd;
  final ValueChanged<QuickLaunchItem>? onLaunch;
  final ValueChanged<String> onRemove;

  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    final add = Column(
      mainAxisSize: MainAxisSize.min,
      children: [
        if (s.dark)
          Container(
            width: 44,
            height: 44,
            decoration: BoxDecoration(shape: BoxShape.circle, color: s.soft),
            child: Icon(LucideIcons.plus, color: s.secondary, size: 20),
          )
        else
          const AndroidIcon('app_grid_add', size: 44),
        const SizedBox(height: 6),
        Text('添加应用', style: s.text(12)),
      ],
    );
    if (items.isEmpty) {
      return GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: onAdd,
        child: CustomPaint(
          painter: _DashedOutline(s.icon.withValues(alpha: .55)),
          child: SizedBox(height: 218, child: Center(child: add)),
        ),
      );
    }
    return LayoutBuilder(
      builder: (context, box) => GridView.builder(
        shrinkWrap: true,
        physics: const NeverScrollableScrollPhysics(),
        gridDelegate: SliverGridDelegateWithFixedCrossAxisCount(
          crossAxisCount: (box.maxWidth / 84).floor().clamp(3, 8),
          mainAxisExtent: 80 + MediaQuery.textScalerOf(context).scale(12),
          crossAxisSpacing: 7,
        ),
        itemCount: items.length + 1,
        itemBuilder: (context, index) {
          if (index == items.length) {
            return GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: onAdd,
              child: Align(alignment: Alignment.topCenter, child: add),
            );
          }
          final item = items[index];
          return GestureDetector(
            behavior: HitTestBehavior.opaque,
            onTap: onLaunch == null ? null : () => onLaunch!(item),
            onLongPress: () async {
              final remove = await showShadDialog<bool>(
                context: context,
                builder: (dialog) => ShadDialog.alert(
                  title: const Text('从快速启动移除？'),
                  description: const Text('仅移除这个快捷方式，远端应用会保留。'),
                  actions: [
                    ShadButton.outline(
                      onPressed: () => Navigator.of(dialog).pop(false),
                      child: const Text('取消'),
                    ),
                    ShadButton(
                      onPressed: () => Navigator.of(dialog).pop(true),
                      child: const Text('移除'),
                    ),
                  ],
                ),
              );
              if (context.mounted && remove == true) onRemove(item.id);
            },
            child: Column(
              children: [
                _AndroidLaunchIcon(item.iconBase64),
                const SizedBox(height: 6),
                Text(
                  item.title,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: s.text(12),
                  textAlign: TextAlign.center,
                ),
              ],
            ),
          );
        },
      ),
    );
  }
}

class _AndroidLaunchIcon extends StatelessWidget {
  const _AndroidLaunchIcon(this.encoded);
  final String encoded;
  @override
  Widget build(BuildContext context) {
    const fallback = HomeIcon(HomeGlyph.defaultApp, size: 44);
    if (encoded.isEmpty) return fallback;
    try {
      return Image.memory(
        base64Decode(encoded),
        width: 44,
        height: 44,
        fit: BoxFit.contain,
        filterQuality: FilterQuality.high,
        errorBuilder: (_, _, _) => fallback,
      );
    } on FormatException {
      return fallback;
    }
  }
}

class _DashedOutline extends CustomPainter {
  const _DashedOutline(this.color);
  final Color color;
  @override
  void paint(Canvas canvas, Size size) {
    final path = Path()
      ..addRRect(AndroidStyle.radius.toRRect((Offset.zero & size).deflate(.5)));
    final paint = Paint()
      ..color = color
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1;
    for (final line in path.computeMetrics()) {
      for (double i = 0; i < line.length; i += 10) {
        canvas.drawPath(line.extractPath(i, i + 6), paint);
      }
    }
  }

  @override
  bool shouldRepaint(_DashedOutline oldDelegate) => oldDelegate.color != color;
}

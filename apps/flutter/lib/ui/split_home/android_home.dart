part of 'mobile_home_shell.dart';

class _AndroidTabs extends StatelessWidget {
  const _AndroidTabs({required this.index, required this.onSelect});
  final int index;
  final ValueChanged<int> onSelect;

  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    const tabs = [('我的设备', 'device'), ('远程协助', 'assist'), ('我的', 'mine')];
    return DecoratedBox(
      decoration: BoxDecoration(
        color: s.bar,
        border: Border(top: BorderSide(color: s.line)),
      ),
      child: SafeArea(
        top: false,
        child: Row(
          children: [
            for (var i = 0; i < tabs.length; i++)
              Expanded(
                child: Semantics(
                  button: true,
                  selected: index == i,
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onTap: () => onSelect(i),
                    child: Container(
                      constraints: const BoxConstraints(minHeight: 62),
                      padding: const EdgeInsets.symmetric(vertical: 7),
                      child: Column(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          AndroidIcon(
                            'home_${tabs[i].$2}_${index == i ? 'selected' : 'normal'}',
                            size: 22,
                            color: index == i
                                ? (s.blue == const Color(0xff377bff)
                                      ? null
                                      : s.blue)
                                : (s.dark ? s.secondary : null),
                          ),
                          const SizedBox(height: 5),
                          Text(
                            tabs[i].$1,
                            style: s.text(
                              10,
                              color: index == i ? s.blue : s.secondary,
                            ),
                          ),
                        ],
                      ),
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

class _AndroidDevices extends StatefulWidget {
  const _AndroidDevices({
    required this.devices,
    required this.onAll,
    required this.onRefresh,
    required this.onConnect,
    required this.onDetail,
    required this.onAssist,
  });
  final List<DeviceEntry> devices;
  final Future<void> Function() onRefresh;
  final VoidCallback onAll, onAssist;
  final ValueChanged<DeviceEntry> onConnect, onDetail;
  @override
  State<_AndroidDevices> createState() => _AndroidDevicesState();
}

bool _available(DeviceEntry d) =>
    d.connected || d.online || (d.lan && !d.presenceKnown);
String _deviceName(DeviceEntry d) =>
    d.displayName.isEmpty ? d.id : d.displayName;

class _AndroidDevicesState extends State<_AndroidDevices>
    with AutomaticKeepAliveClientMixin {
  final _collapsed = <bool>{};
  @override
  bool get wantKeepAlive => true;
  @override
  Widget build(BuildContext context) {
    super.build(context);
    final s = AndroidStyle.of(context);
    final rows = <Widget>[];
    for (final online in [true, false]) {
      final devices = widget.devices
          .where((d) => _available(d) == online)
          .toList();
      if (devices.isEmpty) continue;
      final visible = !_collapsed.contains(online);
      if (rows.isNotEmpty) rows.add(const SizedBox(height: 12));
      rows.add(
        Semantics(
          button: true,
          expanded: visible,
          child: GestureDetector(
            behavior: HitTestBehavior.opaque,
            onTap: () => setState(() {
              if (visible) {
                _collapsed.add(online);
              } else {
                _collapsed.remove(online);
              }
            }),
            child: Container(
              constraints: const BoxConstraints(minHeight: 30),
              padding: const EdgeInsets.only(left: 4, bottom: 8),
              child: Row(
                children: [
                  Text(
                    '${online ? '在线设备' : '离线设备'} ${devices.length}',
                    style: s.text(13, color: s.secondary),
                  ),
                  const SizedBox(width: 6),
                  AnimatedRotation(
                    turns: visible ? .5 : 0,
                    duration: const Duration(milliseconds: 140),
                    child: AndroidIcon(
                      'home_down_arrow',
                      size: 16,
                      color: s.icon,
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      );
      if (visible) {
        for (final d in devices) {
          rows.add(
            _AndroidCard(
              key: ValueKey(d.id),
              device: d,
              onConnect: () => widget.onConnect(d),
              onDetail: () => widget.onDetail(d),
            ),
          );
        }
      }
    }
    return Column(
      children: [
        AndroidPageHeader(
          '可控设备',
          action: GestureDetector(
            behavior: HitTestBehavior.opaque,
            onTap: widget.onAll,
            child: Padding(
              padding: const EdgeInsets.symmetric(vertical: 9),
              child: Container(
                padding: const EdgeInsets.symmetric(
                  horizontal: 10,
                  vertical: 6,
                ),
                decoration: BoxDecoration(
                  color: s.soft,
                  borderRadius: BorderRadius.circular(24),
                ),
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    AndroidIcon('home_all_devices', size: 16, color: s.title),
                    const SizedBox(width: 4),
                    Text('全部设备', style: s.text(12)),
                  ],
                ),
              ),
            ),
          ),
        ),
        Expanded(
          child: _MobilePullToRefresh(
            accent: s.blue,
            textMuted: s.secondary,
            onRefresh: widget.onRefresh,
            child: ListView(
              key: const PageStorageKey('android-devices'),
              padding: const EdgeInsets.fromLTRB(16, 0, 16, 20),
              physics: const AlwaysScrollableScrollPhysics(),
              children: rows.isEmpty
                  ? [
                      const SizedBox(height: 64),
                      Icon(
                        LucideIcons.monitorSmartphone,
                        size: 44,
                        color: s.icon,
                      ),
                      const SizedBox(height: 16),
                      Text(
                        '暂无已保存的可控设备',
                        textAlign: TextAlign.center,
                        style: s.text(16, weight: FontWeight.w600),
                      ),
                      const SizedBox(height: 8),
                      Text(
                        '在远程协助中输入设备 ID 或 IP 地址',
                        textAlign: TextAlign.center,
                        style: s.text(13, color: s.secondary),
                      ),
                      const SizedBox(height: 18),
                      Center(child: _AndroidLink('前往远程协助', widget.onAssist)),
                    ]
                  : rows,
            ),
          ),
        ),
      ],
    );
  }
}

class _AndroidStatus extends StatelessWidget {
  const _AndroidStatus({this.online = true, this.large = false});
  final bool online, large;
  @override
  Widget build(BuildContext context) => Container(
    decoration: BoxDecoration(
      color: large ? const Color(0xff18191b) : const Color(0x99000000),
      borderRadius: BorderRadius.circular(20),
    ),
    padding: EdgeInsets.symmetric(
      horizontal: large ? 8 : 4,
      vertical: large ? 4 : 2,
    ),
    child: Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Container(
          width: large ? 8 : 5,
          height: large ? 8 : 5,
          decoration: BoxDecoration(
            shape: BoxShape.circle,
            color: online ? const Color(0xff16e259) : const Color(0xffabafb5),
          ),
        ),
        const SizedBox(width: 4),
        Text(
          online ? '在线' : '离线',
          style: TextStyle(
            fontSize: large ? 11 : 9,
            height: 1.2,
            color: const Color(0xffffffff),
          ),
        ),
      ],
    ),
  );
}

class _AndroidPreview extends StatelessWidget {
  const _AndroidPreview(this.device);
  final DeviceEntry device;
  @override
  Widget build(BuildContext context) {
    final file = File(device.thumbnailPath);
    final online = _available(device);
    return ColoredBox(
      color: const Color(0xff223449),
      child: device.thumbnailPath.isNotEmpty && file.existsSync()
          ? _buildDevicePreviewImage(file, device: device, online: online)
          : DecoratedBox(
              decoration: BoxDecoration(
                gradient: LinearGradient(
                  begin: Alignment.topLeft,
                  end: Alignment.bottomRight,
                  colors: online
                      ? const [
                          Color(0xff71c7fb),
                          Color(0xff3978f0),
                          Color(0xff233f8f),
                        ]
                      : const [Color(0xffdae1e8), Color(0xffa4b1c4)],
                ),
              ),
              child: const Center(
                child: Icon(
                  LucideIcons.monitor,
                  size: 29,
                  color: Color(0xdfffffff),
                ),
              ),
            ),
    );
  }
}

class _AndroidCard extends StatelessWidget {
  const _AndroidCard({
    super.key,
    required this.device,
    required this.onConnect,
    required this.onDetail,
  });
  final DeviceEntry device;
  final VoidCallback onConnect, onDetail;
  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    final d = device;
    final online = _available(d);
    final name = _deviceName(d);
    return Padding(
      padding: const EdgeInsets.only(bottom: 10),
      child: ClipRRect(
        borderRadius: AndroidStyle.radius,
        child: ColoredBox(
          color: s.surface,
          child: SizedBox(
            height: 72,
            child: Row(
              children: [
                Semantics(
                  button: true,
                  label: '进入远程控制 $name',
                  child: GestureDetector(
                    key: ValueKey('mobile-preview-connect-${d.id}'),
                    behavior: HitTestBehavior.opaque,
                    onTap: online ? onConnect : onDetail,
                    child: SizedBox(
                      width: math.min(
                        124,
                        MediaQuery.sizeOf(context).width * .34,
                      ),
                      child: Stack(
                        fit: StackFit.expand,
                        children: [
                          _AndroidPreview(d),
                          if (online)
                            const Positioned(
                              top: 5,
                              left: 4,
                              child: _AndroidStatus(),
                            ),
                        ],
                      ),
                    ),
                  ),
                ),
                Expanded(
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onTap: onDetail,
                    child: Padding(
                      padding: const EdgeInsets.only(left: 16, right: 14),
                      child: Row(
                        children: [
                          Expanded(
                            child: Column(
                              mainAxisAlignment: MainAxisAlignment.center,
                              crossAxisAlignment: CrossAxisAlignment.start,
                              children: [
                                Text(
                                  name,
                                  maxLines: 1,
                                  overflow: TextOverflow.ellipsis,
                                  style: s.text(
                                    15,
                                    color: online ? s.title : s.secondary,
                                  ),
                                ),
                                const SizedBox(height: 5),
                                Row(children: [
                                  AndroidPlatformBadge(d, active: online),
                                  ControlledBadge(d, mobile: true),
                                ]),
                              ],
                            ),
                          ),
                          Icon(
                            LucideIcons.chevronRight,
                            color: s.icon,
                            size: 16,
                          ),
                        ],
                      ),
                    ),
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class _AndroidRecent extends StatelessWidget {
  const _AndroidRecent({required this.devices, required this.onConnect});
  final List<DeviceEntry> devices;
  final ValueChanged<DeviceEntry> onConnect;
  @override
  Widget build(BuildContext context) {
    if (devices.isEmpty) {
      return Center(
        child: Text('暂无最近连接', style: AndroidStyle.of(context).text(14)),
      );
    }
    return ListView.builder(
      padding: AndroidStyle.margin,
      itemCount: devices.length,
      itemBuilder: (_, i) {
        final d = devices[i];
        return _AndroidCard(
          device: d,
          onConnect: () => onConnect(d),
          onDetail: () => onConnect(d),
        );
      },
    );
  }
}

class _AndroidLink extends StatelessWidget {
  const _AndroidLink(this.label, this.action);
  final String label;
  final VoidCallback action;
  @override
  Widget build(BuildContext context) => Semantics(
    button: true,
    child: GestureDetector(
      onTap: action,
      behavior: HitTestBehavior.opaque,
      child: Padding(
        padding: const EdgeInsets.symmetric(vertical: 12, horizontal: 6),
        child: Text(
          label,
          style: AndroidStyle.of(
            context,
          ).text(13, color: AndroidStyle.of(context).blue),
        ),
      ),
    ),
  );
}

class _AndroidAssist extends StatelessWidget {
  const _AndroidAssist({
    required this.active,
    required this.input,
    required this.onStart,
    required this.onRecent,
    required this.onFavorites,
  });
  final bool active;
  final TextEditingController input;
  final ValueChanged<String> onStart;
  final VoidCallback onRecent, onFavorites;
  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    void connect() {
      final target = normalizePartnerInput(input.text);
      if (target.isNotEmpty) onStart(target);
    }

    return Column(
      children: [
        const AndroidPageHeader('远程协助'),
        Expanded(
          child: ListView(
            keyboardDismissBehavior: ScrollViewKeyboardDismissBehavior.onDrag,
            padding: EdgeInsets.fromLTRB(
              16,
              4,
              16,
              16 + MediaQuery.viewInsetsOf(context).bottom,
            ),
            children: [
              Container(
                padding: const EdgeInsets.fromLTRB(20, 26, 20, 30),
                decoration: BoxDecoration(
                  color: s.surface,
                  borderRadius: AndroidStyle.radius,
                ),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    Text('远控伙伴设备', style: s.text(16)),
                    const SizedBox(height: 14),
                    Text(
                      partnerHelp,
                      style: s
                          .text(13, color: s.secondary)
                          .copyWith(height: 1.42),
                    ),
                    const SizedBox(height: 26),
                    Text(partnerLabel, style: s.text(13)),
                    const SizedBox(height: 8),
                    SizedBox(
                      height: 44,
                      child: ShadInput(
                        controller: input,
                        style: s.text(15),
                        cursorColor: s.blue,
                        placeholder: const Text(partnerPlaceholder),
                        placeholderStyle: s.text(15, color: s.icon),
                        padding: const EdgeInsets.symmetric(
                          horizontal: 12,
                          vertical: 10,
                        ),
                        decoration: ShadDecoration(
                          canMerge: false,
                          color: s.dark ? s.soft : const Color(0xfff1f4f8),
                          border: const ShadBorder(radius: AndroidStyle.radius),
                        ),
                        keyboardType: TextInputType.url,
                        autocorrect: false,
                        enableSuggestions: false,
                        textInputAction: TextInputAction.go,
                        onSubmitted: (_) => connect(),
                      ),
                    ),
                    const SizedBox(height: 24),
                    ValueListenableBuilder(
                      valueListenable: input,
                      builder: (_, v, _) {
                        final enabled = v.text.trim().isNotEmpty;
                        return Semantics(
                          button: true,
                          enabled: enabled,
                          child: GestureDetector(
                            onTap: enabled ? connect : null,
                            child: Container(
                              constraints: const BoxConstraints(minHeight: 48),
                              alignment: Alignment.center,
                              decoration: BoxDecoration(
                                color: enabled
                                    ? s.blue
                                    : s.blue.withValues(alpha: .36),
                                borderRadius: AndroidStyle.radius,
                              ),
                              child: Text(
                                '开始远控',
                                style: s.text(
                                  16,
                                  color: const Color(0xffffffff),
                                ),
                              ),
                            ),
                          ),
                        );
                      },
                    ),
                    const SizedBox(height: 14),
                    Wrap(
                      alignment: WrapAlignment.center,
                      crossAxisAlignment: WrapCrossAlignment.center,
                      children: [
                        _AndroidLink('最近连接', onRecent),
                        Container(
                          width: 1,
                          height: 12,
                          color: s.line,
                          margin: const EdgeInsets.symmetric(horizontal: 16),
                        ),
                        _AndroidLink('收藏设备', onFavorites),
                      ],
                    ),
                  ],
                ),
              ),
              _AndroidHostCard(active: active),
            ],
          ),
        ),
      ],
    );
  }
}

class _AndroidMine extends StatelessWidget {
  const _AndroidMine({
    required this.actions,
    required this.onHistory,
    required this.state,
    required this.deviceId,
    required this.onSettings,
    required this.onFavorites,
    required this.onLock,
    required this.onCopy,
  });
  final MobileHomeShell actions;
  final FarlinkAppState state;
  final String deviceId;
  final ValueChanged<int> onSettings;
  final VoidCallback onHistory, onFavorites, onLock, onCopy;
  @override
  Widget build(BuildContext context) {
    final s = AndroidStyle.of(context);
    final local = state.snapshot.local;
    final account = state.snapshot.account;
    final endpoint = state.snapshot.accountServer;
    Widget item(
      IconData icon,
      String title,
      VoidCallback onTap, {
      String? subtitle,
    }) => AndroidRow(
      title,
      leading: icon == LucideIcons.settings
          ? AndroidIcon('home_profile_setting', size: 20, color: s.title)
          : Icon(icon, size: 19, color: s.title),
      onTap: onTap,
      trailing: subtitle == null
          ? null
          : Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                Text(subtitle, style: s.text(12, color: s.secondary)),
                const SizedBox(width: 6),
                Icon(LucideIcons.chevronRight, size: 16, color: s.icon),
              ],
            ),
    );
    return ListView(
      padding: const EdgeInsets.fromLTRB(16, 18, 16, 24),
      children: [
        GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: account.signedIn || account.busy
              ? null
              : actions.onOpenAccount,
          child: Row(
            children: [
              const AndroidIcon('home_profile_avatar', size: 64),
              const SizedBox(width: 12),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      _accountTitle(account),
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: s.text(21, weight: FontWeight.w600),
                    ),
                    const SizedBox(height: 4),
                    if (account.signedIn)
                      Text(
                        endpoint.host.isEmpty
                            ? '已登录'
                            : '${endpoint.host}:${endpoint.port}',
                        style: s.text(13, color: s.secondary),
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                      )
                    else if (!account.busy)
                      Row(
                        children: [
                          Text('登录或注册', style: s.text(13, color: s.secondary)),
                          Icon(
                            LucideIcons.chevronRight,
                            size: 14,
                            color: s.icon,
                          ),
                        ],
                      ),
                  ],
                ),
              ),
            ],
          ),
        ),
        if (account.signedIn) const _MobileAccountActions(),
        SizedBox(height: account.signedIn ? 14 : 28),
        GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: deviceId.isEmpty ? () => onSettings(3) : onCopy,
          child: Container(
            padding: const EdgeInsets.all(16),
            decoration: BoxDecoration(
              borderRadius: AndroidStyle.radius,
              gradient: LinearGradient(
                colors: [
                  s.blue.withValues(alpha: .15),
                  s.blue.withValues(alpha: .06),
                ],
              ),
            ),
            child: Row(
              children: [
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(
                        deviceId.isEmpty ? '本机设备' : '本机 ID  $deviceId',
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: s.text(16, weight: FontWeight.w500),
                      ),
                      const SizedBox(height: 4),
                      Text(
                        local.signalConnected
                            ? '信令已连接'
                            : local.signalTlsError
                            ? '请核对服务器证书'
                            : local.serverHost.isEmpty
                            ? '尚未配置信令服务器'
                            : '信令未连接',
                        style: s.text(12, color: s.secondary),
                      ),
                    ],
                  ),
                ),
                Icon(
                  deviceId.isEmpty
                      ? LucideIcons.chevronRight
                      : LucideIcons.copy,
                  size: 19,
                  color: s.blue,
                ),
              ],
            ),
          ),
        ),
        const SizedBox(height: 10),
        AndroidGroup(
          children: [
            item(LucideIcons.history, '连接记录', onHistory),
            item(
              LucideIcons.server,
              '信令服务器设置',
              () => onSettings(3),
              subtitle: local.selfHosted ? '自建' : '默认',
            ),
            item(LucideIcons.bookmark, '收藏设备', onFavorites),
            if (state.appLock?.enabled == true)
              item(LucideIcons.lock, '安全锁定', onLock),
            item(LucideIcons.settings, '设置', () => onSettings(0)),
            item(
              LucideIcons.info,
              '关于 Farlink',
              actions.onOpenAbout,
              subtitle: local.version,
            ),
          ],
        ),
      ],
    );
  }
}

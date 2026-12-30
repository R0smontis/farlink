import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/local_preferences.dart';
import '../../core/route_preferences.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'video_size_dialog.dart';

/// 设备偏好设置编辑弹窗（预设连接方式：自动 / 直连 / 打洞 / 中继，及默认画质与帧率）。
class DevicePreferencesDialog extends ConsumerStatefulWidget {
  const DevicePreferencesDialog({super.key, required this.device});

  final DeviceEntry device;

  @override
  ConsumerState<DevicePreferencesDialog> createState() =>
      _DevicePreferencesDialogState();
}

class _DevicePreferencesDialogState
    extends ConsumerState<DevicePreferencesDialog> {
  late String _connectionMode;
  late int _ipFamily;
  final _fps = TextEditingController();
  final _mbps = TextEditingController();
  bool _editingFps = false;
  bool _editingBitrate = false;
  late TextEditingController _lanAddrCtrl;
  late TextEditingController _lanPortCtrl;
  late String _route;
  late final Map<String, RouteQuality> _profiles;
  RouteQuality get _quality => _profiles[_route]!;
  String? _errorText;

  static const _modes = [
    ('auto', '自动', '局域网优先直连，跨网先中继并持续尝试 P2P 打洞'),
    ('direct', '直连', '直接连接目标局域网 IP 与端口'),
    ('p2p', '打洞', '仅通过 P2P 打洞建立连接，不使用中继'),
    ('relay', '中继', '强制通过安全中继服务器转发流量'),
  ];

  @override
  void initState() {
    super.initState();
    final d = widget.device;
    final controller = ref.read(farlinkControllerProvider.notifier);
    final pref = controller.connectionPreference(d);
    _ipFamily = controller.deviceIpFamily(d);
    _connectionMode = _modes.any((e) => e.$1 == pref.mode) ? pref.mode : 'auto';
    _lanAddrCtrl = TextEditingController(text: pref.address);
    _lanPortCtrl = TextEditingController(text: '${pref.port}');
    _route = d.lan || _connectionMode == 'direct' ? 'lan'
        : _connectionMode == 'relay' ? 'relay' : 'direct';
    _profiles = {for (final route in routeNames.keys) route: controller.deviceQuality(d, route)};
    _loadFields();
  }

  @override
  void dispose() {
    _fps.dispose();
    _mbps.dispose();
    _lanAddrCtrl.dispose();
    _lanPortCtrl.dispose();
    super.dispose();
  }

  void _loadFields() {
    _editingFps = !routeFrameRates.contains(_quality.fps);
    _editingBitrate = _quality.customBps != null;
    _fps.text = '${_quality.fps}';
    _mbps.text = '${_quality.bitrate ~/ 1000000}';
    _errorText = null;
  }

  bool _commitFields() {
    final fps = int.tryParse(_fps.text) ?? 0;
    final mbps = int.tryParse(_mbps.text) ?? 0;
    if (_editingFps && (fps < 15 || fps > 240)) {
      setState(() => _errorText = '自定义帧率请输入 15–240 之间的整数');
      return false;
    }
    if (_editingBitrate && (mbps < 1 || mbps > 500)) {
      setState(() => _errorText = '自定义码率请输入 1–500 之间的整数');
      return false;
    }
    if (_editingFps) _profiles[_route] = _quality.withFps(fps);
    if (_editingBitrate) _profiles[_route] = _quality.custom(mbps * 1000000, _quality.size);
    return true;
  }

  void _selectRoute(String route, {String? mode}) {
    if (!_commitFields()) return;
    setState(() {
      if (mode != null) _connectionMode = mode;
      _route = route;
      _loadFields();
    });
  }

  Widget _number(TextEditingController controller, String hint) => ShadInput(
    key: ValueKey(controller == _mbps ? 'route-custom-mbps' : 'route-custom-fps'),
    controller: controller,
    keyboardType: TextInputType.number,
    inputFormatters: [FilteringTextInputFormatter.digitsOnly, LengthLimitingTextInputFormatter(3)],
    placeholder: Text(hint),
    onChanged: (_) => setState(() => _errorText = null),
  );

  Widget _options<T>(Map<T, String> options, T? selected, ValueChanged<T> select) => Row(
    children: [
      for (final (index, e) in options.entries.indexed) ...[
        if (index > 0) const SizedBox(width: 6),
        Expanded(child: _ChoiceChip(label: e.value, selected: e.key == selected, onTap: () => select(e.key))),
      ],
    ],
  );

  void _save() {
    if (!_commitFields()) return;
    final addr = _lanAddrCtrl.text.trim();
    final portText = _lanPortCtrl.text.trim();
    final port = portText.isEmpty ? 52888 : int.tryParse(portText) ?? 0;
    if (port < 1 || port > 65535) {
      setState(() => _errorText = '端口请输入 1–65535 之间的数字');
      return;
    }
    if ((_connectionMode == 'direct' || widget.device.lan) &&
        addr.isNotEmpty && !matchesIpFamily(addr, _ipFamily)) {
      setState(() => _errorText = '直连地址与选择的 IP 版本不符');
      return;
    }
    if (_connectionMode == 'direct' && addr.isEmpty && !widget.device.lan) {
      setState(() => _errorText = '直连模式请填写目标局域网地址');
      return;
    }
    final controller = ref.read(farlinkControllerProvider.notifier);
    final ok = controller.updateDevicePreferences(
      device: widget.device,
      connectionMode: _connectionMode,
      lanAddress: addr,
      lanPort: port,
      qualityPreset: _profiles[widget.device.lan ? 'lan' : 'direct']!.preset,
      targetFps: _profiles[widget.device.lan ? 'lan' : 'direct']!.fps,
    );
    if (ok && mounted) {
      controller.setDeviceIpFamily(widget.device, _ipFamily);
      controller.saveRouteProfiles(widget.device, _profiles);
      Navigator.of(context).pop(true);
    }
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final prefs = ref.watch(farlinkControllerProvider.select((s) => s.snapshot.local.preferences));
    final customTiers = prefs.bitrateTiers ?? defaultBitrateTiers;
    final name = widget.device.displayName.isNotEmpty
        ? widget.device.displayName
        : widget.device.id;

    return ShadDialog(
      closeIcon: const HomeDialogClose(),
      title: Text('设备偏好设置 · $name'),
      description: const Text('配置此设备的默认连接方式及预设画质参数。'),
      actions: [
        ShadButton.outline(
          onPressed: () => Navigator.of(context).pop(false),
          child: const Text('取消'),
        ),
        ShadButton(onPressed: _save, child: const Text('保存')),
      ],
      child: SizedBox(
        width: 420,
        child: SingleChildScrollView(child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Text(
              '预设连接方式',
              style: TextStyle(
                fontSize: 12.5,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
            const SizedBox(height: 8),
            Row(
              children: [
                for (final (mode, label, _) in _modes) ...[
                  Expanded(
                    child: _ChoiceChip(
                      label: label,
                      selected: _connectionMode == mode,
                      onTap: () => _selectRoute(switch (mode) {
                        'direct' => 'lan',
                        'relay' => 'relay',
                        'p2p' => 'direct',
                        _ => _route,
                      }, mode: mode),
                    ),
                  ),
                  if (mode != 'relay') const SizedBox(width: 8),
                ],
              ],
            ),
            const SizedBox(height: 6),
            Text(
              _modes.firstWhere((e) => e.$1 == _connectionMode).$3,
              style: TextStyle(fontSize: 11.5, color: tokens.textMuted),
            ),
            if (_connectionMode == 'direct' || widget.device.lan) ...[
              const SizedBox(height: 14),
              Row(
                children: [
                  Expanded(
                    flex: 3,
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          '直连地址 (IPv4 / IPv6)',
                          style: TextStyle(
                            fontSize: 12,
                            color: tokens.textSecondary,
                          ),
                        ),
                        const SizedBox(height: 4),
                        ShadInput(
                          controller: _lanAddrCtrl,
                          placeholder: const Text('例如 192.168.1.20'),
                        ),
                      ],
                    ),
                  ),
                  const SizedBox(width: 10),
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          '端口',
                          style: TextStyle(
                            fontSize: 12,
                            color: tokens.textSecondary,
                          ),
                        ),
                        const SizedBox(height: 4),
                        ShadInput(
                          controller: _lanPortCtrl,
                          placeholder: const Text('52888'),
                        ),
                      ],
                    ),
                  ),
                ],
              ),
            ],
            const SizedBox(height: 14),
            const Text('IP 版本'),
            const SizedBox(height: 8),
            _options(ipFamilyLabels, _ipFamily, (value) => setState(() => _ipFamily = value)),
            const SizedBox(height: 14),
            const Text('按线路分别记忆画质、帧率和色彩'),
            const SizedBox(height: 8),
            Row(children: [
              for (final entry in routeNames.entries) ...[
                if (entry.key != 'lan') const SizedBox(width: 6),
                Expanded(child: _ChoiceChip(
                  label: '${entry.value}画质',
                  selected: _route == entry.key,
                  onTap: () => _selectRoute(entry.key),
                )),
              ],
            ]),
            const SizedBox(height: 14),
            const Text('画质'),
            const SizedBox(height: 8),
            _options({for (final entry in presetNames.indexed.toList().reversed) entry.$1: entry.$2},
                _editingBitrate ? null : _quality.preset, (value) => setState(() {
              _profiles[_route] = _quality.withPreset(value);
              _editingBitrate = false;
              _mbps.text = '${_quality.bitrate ~/ 1000000}';
              _errorText = null;
            })),
            const SizedBox(height: 8),
            Row(children: [
              Expanded(child: Text(_editingBitrate ? '自定义码率' :
                  '${presetSizes[_quality.preset]} · ${_quality.bitrate ~/ 1000000} Mbps',
                  style: TextStyle(fontSize: 12, color: tokens.textSecondary))),
              if (!_editingBitrate) const Text('自定义码率', style: TextStyle(fontSize: 12)),
              const SizedBox(width: 8),
              ShadSwitch(
                key: const ValueKey('route-bitrate'),
                value: _editingBitrate, onChanged: (enabled) => setState(() {
                  _editingBitrate = enabled;
                  _errorText = null;
                  if (!enabled) {
                    _profiles[_route] = _quality.withPreset(_quality.preset);
                    _mbps.text = '${_quality.bitrate ~/ 1000000}';
                  }
                }),
              ),
            ]),
            if (_editingBitrate) ...[
              const SizedBox(height: 8),
              Row(children: [
                Expanded(child: _number(_mbps, '1–500')),
                const SizedBox(width: 8),
                const Text('Mbps · 1–500', style: TextStyle(fontSize: 12)),
              ]),
              const SizedBox(height: 6),
              Wrap(spacing: 6, runSpacing: 4, children: [
                for (final tier in customTiers.where((t) => t.mbps > 0))
                  SizedBox(width: 92, child: _ChoiceChip(
                    label: '${tier.name} ${tier.mbps}M', selected: _mbps.text == '${tier.mbps}',
                    onTap: () => setState(() => _mbps.text = '${tier.mbps}'),
                  )),
              ]),
              const SizedBox(height: 10),
              Row(children: [
                const Expanded(child: Text('分辨率上限', style: TextStyle(fontSize: 12))),
                ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  onPressed: () async {
                    final selected = await chooseVideoSize(context, _quality.size);
                    if (!mounted || selected == null) return;
                    setState(() => _profiles[_route] = _quality.custom(_quality.bitrate, selected));
                  },
                  child: Text(customVideoSizes.containsKey(_quality.size)
                      ? '自定义分辨率…' : videoSizeLabel(_quality.size)),
                ),
              ]),
              const SizedBox(height: 6),
              _options(customVideoSizes, _quality.size, (size) => setState(() {
                _profiles[_route] = _quality.custom(_quality.bitrate, size);
              })),
            ],
            const SizedBox(height: 14),
            const Text('目标帧率'),
            const SizedBox(height: 8),
            _options({for (final fps in routeFrameRates) fps: '$fps fps', 0: '自定义'},
                _editingFps ? 0 : _quality.fps, (fps) => setState(() {
              _editingFps = fps == 0;
              if (!_editingFps) {
                _fps.text = '$fps';
                _profiles[_route] = _quality.withFps(fps);
              }
              _errorText = null;
            })),
            if (_editingFps) ...[
              const SizedBox(height: 6),
              Row(children: [
                Expanded(child: _number(_fps, '15–240')),
                const SizedBox(width: 8),
                const Text('fps · 15–240', style: TextStyle(fontSize: 12)),
              ]),
              const SizedBox(height: 6),
              _options({for (final fps in const [24, 45, 75, 100, 165, 240]) fps: '$fps'},
                  int.tryParse(_fps.text), (fps) => setState(() => _fps.text = '$fps')),
            ],
            const SizedBox(height: 14),
            const Text('色彩模式'),
            const SizedBox(height: 8),
            _options(const {false: '普通色彩 4:2:0', true: '真彩 4:4:4'}, _quality.trueColor ?? true,
              (color) => setState(() => _profiles[_route] = _quality.withColor(color))),
            const SizedBox(height: 14),
            Row(children: [
              Expanded(child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                Text('HDR 画质', style: TextStyle(fontSize: 12.5,
                    fontWeight: FontWeight.w600, color: tokens.textPrimary)),
                const Text('连接时自动请求 HDR，不支持时使用 SDR。', style: TextStyle(fontSize: 12)),
              ])),
              ShadSwitch(
                key: const ValueKey('route-hdr'),
                value: _quality.hdr ?? false,
                onChanged: (enabled) => setState(() => _profiles[_route] = _quality.withHdr(enabled)),
              ),
            ]),
            if (_errorText != null) ...[
              const SizedBox(height: 10),
              Text(
                _errorText!,
                style: TextStyle(fontSize: 12, color: tokens.danger),
              ),
            ],
          ],
        )),
      ),
    );
  }
}

class _ChoiceChip extends StatelessWidget {
  const _ChoiceChip({
    required this.label,
    required this.selected,
    required this.onTap,
  });

  final String label;
  final bool selected;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return GestureDetector(
      onTap: onTap,
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        child: Container(
          height: 32,
          alignment: Alignment.center,
          decoration: BoxDecoration(
            color: selected ? tokens.keycapBg : tokens.cardBg,
            borderRadius: farlinkButtonRadius,
            border: Border.all(
              color: selected ? tokens.brandBlue : tokens.border,
            ),
          ),
          child: FittedBox(fit: BoxFit.scaleDown, child: Text(
            label,
            style: TextStyle(
              fontSize: 12,
              fontWeight: selected ? FontWeight.w600 : FontWeight.w500,
              color: selected ? tokens.keycapText : tokens.textPrimary,
            ),
          )),
        ),
      ),
    );
  }
}

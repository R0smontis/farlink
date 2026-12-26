import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/route_preferences.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';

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

  static const _qualities = [
    (4, '省流'),
    (3, '标清'),
    (2, '高清'),
    (1, '超清'),
    (0, '原画'),
  ];

  static const _fpsOptions = routeFrameRates;

  @override
  void initState() {
    super.initState();
    final d = widget.device;
    final controller = ref.read(farlinkControllerProvider.notifier);
    final pref = controller.connectionPreference(d);
    _connectionMode = _modes.any((e) => e.$1 == pref.mode) ? pref.mode : 'auto';
    _lanAddrCtrl = TextEditingController(text: pref.address);
    _lanPortCtrl = TextEditingController(text: '${pref.port}');
    _route = d.lan || _connectionMode == 'direct' ? 'lan'
        : _connectionMode == 'relay' ? 'relay' : 'direct';
    _profiles = {for (final route in routeNames.keys) route: controller.deviceQuality(d, route)};
  }

  @override
  void dispose() {
    _lanAddrCtrl.dispose();
    _lanPortCtrl.dispose();
    super.dispose();
  }

  void _save() {
    final addr = _lanAddrCtrl.text.trim();
    final portText = _lanPortCtrl.text.trim();
    final port = int.tryParse(portText) ?? 52888;
    if (port < 1 || port > 65535) {
      setState(() => _errorText = '端口请输入 1–65535 之间的数字');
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
      controller.saveRouteProfiles(widget.device, _profiles);
      Navigator.of(context).pop(true);
    }
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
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
                      onTap: () => setState(() {
                        _connectionMode = mode;
                        _route = switch (mode) {
                          'direct' => 'lan',
                          'relay' => 'relay',
                          'p2p' => 'direct',
                          _ => _route,
                        };
                        _errorText = null;
                      }),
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
                          '直连地址 (IP / 主机名)',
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
            const Text('按线路分别记忆画质、帧率和 HDR'),
            const SizedBox(height: 8),
            Row(children: [
              for (final entry in routeNames.entries) ...[
                if (entry.key != 'lan') const SizedBox(width: 6),
                Expanded(child: _ChoiceChip(
                  label: '${entry.value}画质',
                  selected: _route == entry.key,
                  onTap: () => setState(() => _route = entry.key),
                )),
              ],
            ]),
            const SizedBox(height: 14),
            Text(
              '预设画质档位',
              style: TextStyle(
                fontSize: 12.5,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
            const SizedBox(height: 8),
            Row(
              children: [
                for (final (preset, label) in _qualities) ...[
                  Expanded(
                    child: _ChoiceChip(
                      label: label,
                      selected: _quality.preset == preset,
                      onTap: () => setState(() => _profiles[_route] =
                          RouteQuality(preset, _quality.fps, hdr: _quality.hdr)),
                    ),
                  ),
                  if (preset != _qualities.last.$1) const SizedBox(width: 6),
                ],
              ],
            ),
            const SizedBox(height: 14),
            Text(
              '目标帧率',
              style: TextStyle(
                fontSize: 12.5,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
            const SizedBox(height: 8),
            Row(
              children: [
                for (final fps in _fpsOptions) ...[
                  Expanded(
                    child: _ChoiceChip(
                      label: '$fps fps',
                      selected: _quality.fps == fps,
                      onTap: () => setState(() => _profiles[_route] =
                          RouteQuality(_quality.preset, fps, customBps: _quality.customBps, hdr: _quality.hdr)),
                    ),
                  ),
                  if (fps != _fpsOptions.last) const SizedBox(width: 6),
                ],
              ],
            ),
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

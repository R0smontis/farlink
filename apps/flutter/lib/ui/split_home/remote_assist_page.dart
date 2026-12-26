import 'package:flutter/foundation.dart' show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/form_dialog.dart';
import '../widgets/home_icon.dart';
import 'windows_home_layout.dart';

/// 改版后的 Remote Assist page:
/// - Upper card `本设备`: toggle + large tabular ID + password reveal/refresh/edit +
///   `复制并分享` soft button + live LAN direct host endpoint & password block.
/// - Lower card `远控伙伴设备`: subtitle + rounded ID input with history chevron +
///   a unified Mac target field or separate direct-connect action, and recent devices.
class RemoteAssistPage extends ConsumerStatefulWidget {
  const RemoteAssistPage({
    super.key,
    required this.onConnectPartner,
    required this.onOpenSecuritySettings,
    required this.onOpenLanConnect,
    this.onOpenNetworkSettings,
  });

  final void Function(String partnerId) onConnectPartner;
  final VoidCallback onOpenSecuritySettings;
  final VoidCallback onOpenLanConnect;
  final VoidCallback? onOpenNetworkSettings;

  @override
  ConsumerState<RemoteAssistPage> createState() => _RemoteAssistPageState();
}

class _RemoteAssistPageState extends ConsumerState<RemoteAssistPage>
    with WidgetsBindingObserver {
  final _partnerCtrl = TextEditingController();
  final _historyPopoverCtrl = ShadPopoverController();
  bool _showPassword = true;
  bool _showLanPassword = true;
  String? _suggestedPartner;
  bool _mayReadClipboard = false;
  int _clipboardVisit = 0;
  static final _sharedId = RegExp(
    r'^(?:设备\s*ID|Device\s+ID)\s*[:：]\s*([0-9]{3} ?[0-9]{3} ?[0-9]{3})\s*$',
    caseSensitive: false,
  );
  static final _plainId = RegExp(r'^[0-9]{3} ?[0-9]{3} ?[0-9]{3}$');

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (mounted) setState(() {});
  }

  void _updateClipboardVisit(bool visible) {
    if (visible == _mayReadClipboard) return;
    _mayReadClipboard = visible;
    _suggestedPartner = null;
    final visit = ++_clipboardVisit;
    if (!visible) return;
    WidgetsBinding.instance.addPostFrameCallback((_) async {
      if (!mounted ||
          visit != _clipboardVisit ||
          WidgetsBinding.instance.lifecycleState != AppLifecycleState.resumed ||
          ModalRoute.isCurrentOf(context) != true ||
          ref
                  .read(farlinkControllerProvider)
                  .snapshot
                  .local
                  .preferences
                  .clipboardAssistDetect !=
              true) {
        return;
      }
      String? text;
      try {
        text = (await Clipboard.getData(Clipboard.kTextPlain))?.text;
      } on PlatformException {
        return;
      }
      if (!mounted ||
          visit != _clipboardVisit ||
          text == null ||
          text.length > 4096) {
        return;
      }
      final newline = text.indexOf('\n');
      final firstLine =
          (newline < 0 ? text : text.substring(0, newline)).trim();
      final candidate = newline < 0 && _plainId.hasMatch(firstLine)
          ? firstLine
          : _sharedId.firstMatch(firstLine)?.group(1);
      final id = candidate?.replaceAll(' ', '');
      if (id == null ||
          id == ref.read(farlinkControllerProvider).snapshot.local.deviceId) {
        return;
      }
      setState(() => _suggestedPartner = id);
    });
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _partnerCtrl.dispose();
    _historyPopoverCtrl.dispose();
    super.dispose();
  }

  String _formatId(String id) {
    if (id.length == 9) {
      return '${id.substring(0, 3)} ${id.substring(3, 6)} ${id.substring(6)}';
    }
    return id.isEmpty ? '未分配' : id;
  }

  String _passwordErrorText(String code) => switch (code) {
    'six_only' => '当前信令服务器仅允许设置 6 位访问密码。',
    'uncertain' => '密码修改结果尚未确认，正在重新连接服务器核实。',
    'rejected' => '服务器未接受密码修改，原密码保持不变。',
    'signal_disconnected' => '信令服务未连接，无法修改远程密码。',
    _ => '未能更新访问密码。',
  };

  Future<void> _openEditPasswordDialog({
    required bool lan,
    required String current,
  }) async {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final saved = await showShadDialog<String>(
      context: context,
      barrierColor: formBackdrop,
      builder: (_) => _AccessPasswordDialog(lan: lan, current: current),
    );
    if (saved == null || !mounted) return;
    if (lan) {
      ctrl.setLanPassword(saved);
    } else {
      ctrl.setHostPassword(saved);
    }
  }

  void _copyShareCredentials(LocalDeviceState local, FarlinkController ctrl) {
    if (local.deviceId.isNotEmpty && local.password.isNotEmpty) {
      final text =
          '设备 ID: ${_formatId(local.deviceId)}\n访问密码: ${local.password}';
      Clipboard.setData(ClipboardData(text: text));
      ctrl.emitToast('已复制设备 ID 与访问密码');
      return;
    }
    if (local.lanAddress.isNotEmpty && local.lanPassword.isNotEmpty) {
      final text =
          '局域网直连: ${local.lanAddress}:${local.lanPort}\n直连密码: ${local.lanPassword}';
      Clipboard.setData(ClipboardData(text: text));
      ctrl.emitToast('已复制局域网直连地址与密码');
      return;
    }
    ctrl.emitToast('当前暂无可用连接密码，请先连接信令或等待局域网就绪', isError: true);
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final local = state.snapshot.local;
    _updateClipboardVisit(
      state.snapshot.coreLoaded &&
          !state.mobileViewer &&
          local.preferences.clipboardAssistDetect == true &&
          ModalRoute.isCurrentOf(context) == true &&
          WidgetsBinding.instance.lifecycleState == AppLifecycleState.resumed,
    );
    void submit(String input) {
      final target = defaultTargetPlatform == TargetPlatform.macOS &&
              input.contains(RegExp(r'[:.：]'))
          ? input.trim()
          : input.replaceAll(' ', '').trim();
      if (target.isNotEmpty) widget.onConnectPartner(target);
    }

    final canConnect = _partnerCtrl.text.replaceAll(' ', '').trim().isNotEmpty;
    final recentIds = state.snapshot.devices
        .where((d) => !d.lan && d.id.isNotEmpty)
        .toList();
    final hasPassword = local.password.isNotEmpty;
    final showLanBlock =
        !state.mobileViewer &&
        (local.lanAvailable ||
            local.lanPassword.isNotEmpty ||
            local.lanAddress.isNotEmpty);

    final mac =
        defaultTargetPlatform == TargetPlatform.macOS && !state.mobileViewer;
    final lightMac =
        mac && ShadTheme.of(context).brightness == Brightness.light;
    final inactive = mac && state.configuredRemoteAssist == false;
    final card = BoxDecoration(
      color: lightMac ? const Color(0xFFF9F9F9) : tokens.cardBg,
      borderRadius: mac ? BorderRadius.circular(5) : farlinkPanelRadius,
      border: Border.all(
        color: lightMac ? const Color(0xFFEBEBEB) : tokens.border,
      ),
    );
    final rule = lightMac ? const Color(0xFFEBEBEB) : tokens.separator;
    final softFill = lightMac ? const Color(0xFFEDEDED) : tokens.softButtonBg;
    final credentialLabel = inactive ? tokens.textMuted : tokens.textSecondary;
    final titleStyle = TextStyle(
      fontSize: 16,
      fontWeight: FontWeight.w600,
      height: mac ? 1.375 : null,
      letterSpacing: mac ? 0.5 : null,
      color: tokens.textPrimary,
    );

    Widget scrollView(EdgeInsets padding) => SingleChildScrollView(
      padding: padding,
      child: Center(
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 760),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              if (!state.mobileViewer) ...[
                // Upper Card: 本设备
                Container(
                  padding: mac
                      ? EdgeInsets.fromLTRB(15, 19, 15, showLanBlock ? 8 : 31)
                      : const EdgeInsets.all(22),
                  decoration: card,
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      _deviceHeader(
                        mac: mac,
                        title: Text(
                          '本设备',
                          style: inactive
                              ? titleStyle.copyWith(color: tokens.textMuted)
                              : titleStyle,
                        ),
                        badge: _SignalBadge(local: local, tokens: tokens),
                        label: Text(
                          '允许他人远程协助',
                          style: TextStyle(
                            fontSize: 13,
                            color: tokens.textPrimary,
                          ),
                        ),
                        toggle: ShadSwitch(
                          enabled: state.configuredRemoteAssist != null,
                          value: state.configuredRemoteAssist ?? false,
                          onChanged: ctrl.setAllowRemoteAssist,
                          uncheckedTrackColor: lightMac
                              ? const Color(0xFFDFDFDF)
                              : null,
                        ),
                      ),
                      Container(
                        height: 1,
                        margin: mac
                            ? EdgeInsets.only(
                                top: 19,
                                bottom: showLanBlock ? 12 : 27,
                              )
                            : const EdgeInsets.symmetric(vertical: 16),
                        color: rule,
                      ),
                      LayoutBuilder(
                        builder: (context, box) {
                          final narrow = box.maxWidth < 520;
                          final labelStyle = TextStyle(
                            fontSize: mac ? 12 : 12.5,
                            height: mac ? 1.4 : null,
                            color: credentialLabel,
                          );
                          final idColumn = Column(
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: [
                              Text('本设备 ID', style: labelStyle),
                              SizedBox(height: mac ? 4 : 10),
                              Row(
                                children: [
                                  Flexible(
                                    child: Text(
                                      _formatId(local.deviceId),
                                      style: TextStyle(
                                        fontSize: local.deviceId.isEmpty
                                            ? 18
                                            : mac
                                            ? 20
                                            : 22,
                                        height: mac ? 1.7 : null,
                                        fontWeight: FontWeight.w600,
                                        letterSpacing: 0.6,
                                        fontFeatures: const [
                                          FontFeature.tabularFigures(),
                                        ],
                                        color: local.deviceId.isEmpty
                                            ? tokens.textMuted
                                            : tokens.textPrimary,
                                      ),
                                    ),
                                  ),
                                  if (local.deviceId.isNotEmpty) ...[
                                    const SizedBox(width: 4),
                                    _SubtleIconBtn(
                                      icon: HomeGlyph.copy,
                                      tooltip: '复制设备 ID',
                                      onTap: () {
                                        Clipboard.setData(
                                          ClipboardData(text: local.deviceId),
                                        );
                                        ctrl.emitToast('已复制设备 ID');
                                      },
                                    ),
                                  ],
                                ],
                              ),
                            ],
                          );

                          final passwordColumn = Column(
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: [
                              Text('访问密码', style: labelStyle),
                              SizedBox(height: mac ? 4 : 10),
                              ..._passwordLine(
                                mac: mac,
                                narrow: narrow,
                                value: hasPassword
                                    ? Text(
                                        _showPassword
                                            ? local.password
                                            : '••••••••',
                                        overflow: mac
                                            ? null
                                            : TextOverflow.ellipsis,
                                        style: TextStyle(
                                          fontSize: mac ? 20 : 22,
                                          height: mac ? 1.35 : null,
                                          fontWeight: FontWeight.w600,
                                          letterSpacing: 0.8,
                                          fontFeatures: const [
                                            FontFeature.tabularFigures(),
                                          ],
                                          color: tokens.textPrimary,
                                        ),
                                      )
                                    : Wrap(
                                        spacing: 8,
                                        crossAxisAlignment:
                                            WrapCrossAlignment.center,
                                        children: [
                                          Text(
                                            !local.signalConnected
                                                ? '未连接信令'
                                                : local.passwordChangePending
                                                ? '更新中…'
                                                : '获取中…',
                                            style: TextStyle(
                                              fontSize: 15,
                                              fontWeight: FontWeight.w500,
                                              color: tokens.textMuted,
                                            ),
                                          ),
                                          if (!local.signalConnected)
                                            GestureDetector(
                                              onTap:
                                                  widget
                                                      .onOpenNetworkSettings ??
                                                  widget.onOpenSecuritySettings,
                                              child: MouseRegion(
                                                cursor:
                                                    SystemMouseCursors.click,
                                                child: Container(
                                                  padding:
                                                      const EdgeInsets.symmetric(
                                                        horizontal: 8,
                                                        vertical: 3,
                                                      ),
                                                  decoration: BoxDecoration(
                                                    color: tokens.keycapBg,
                                                    borderRadius:
                                                        farlinkButtonRadius,
                                                  ),
                                                  child: Text(
                                                    '配置服务器',
                                                    style: TextStyle(
                                                      fontSize: 11.5,
                                                      fontWeight:
                                                          FontWeight.w500,
                                                      color: tokens.keycapText,
                                                    ),
                                                  ),
                                                ),
                                              ),
                                            ),
                                        ],
                                      ),
                                actions: [
                                  if (hasPassword) ...[
                                    _SubtleIconBtn(
                                      icon: _showPassword
                                          ? HomeGlyph.eye
                                          : HomeGlyph.eyeOff,
                                      tooltip: _showPassword ? '隐藏密码' : '显示密码',
                                      onTap: () => setState(
                                        () => _showPassword = !_showPassword,
                                      ),
                                    ),
                                    const SizedBox(width: 2),
                                  ],
                                  _SubtleIconBtn(
                                    icon: HomeGlyph.refreshPassword,
                                    tooltip: '随机刷新访问密码',
                                    enabled:
                                        local.signalConnected &&
                                        !local.passwordChangePending,
                                    onTap: ctrl.refreshHostPassword,
                                  ),
                                  const SizedBox(width: 2),
                                  _SubtleIconBtn(
                                    icon: HomeGlyph.edit,
                                    tooltip: '自定义访问密码',
                                    enabled:
                                        local.signalConnected &&
                                        !local.passwordChangePending,
                                    onTap: () => _openEditPasswordDialog(
                                      lan: false,
                                      current: local.password,
                                    ),
                                  ),
                                  const SizedBox(width: 2),
                                  _SubtleIconBtn(
                                    icon: HomeGlyph.preferences,
                                    tooltip: '安全验证设置',
                                    onTap: widget.onOpenSecuritySettings,
                                  ),
                                ],
                                share: _SoftActionButton(
                                  label: '复制并分享',
                                  mac: mac,
                                  onTap: () =>
                                      _copyShareCredentials(local, ctrl),
                                ),
                              ),
                              if (local.passwordChangeError.isNotEmpty) ...[
                                const SizedBox(height: 6),
                                Text(
                                  _passwordErrorText(
                                    local.passwordChangeError,
                                  ),
                                  style: TextStyle(
                                    fontSize: 12,
                                    color: tokens.warning,
                                  ),
                                ),
                              ],
                            ],
                          );

                          if (narrow) {
                            return Column(
                              crossAxisAlignment: CrossAxisAlignment.stretch,
                              children: [
                                idColumn,
                                const SizedBox(height: 16),
                                passwordColumn,
                              ],
                            );
                          }
                          return Row(
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: [
                              // At 600 pt, the inner width is 568 pt with 212 pt for the ID.
                              Expanded(flex: mac ? 212 : 4, child: idColumn),
                              Expanded(
                                flex: mac ? 356 : 6,
                                child: passwordColumn,
                              ),
                            ],
                          );
                        },
                      ),
                      if (showLanBlock) ...[
                        Container(
                          height: 1,
                          margin: EdgeInsets.symmetric(vertical: mac ? 6 : 16),
                          color: rule,
                        ),
                        Wrap(
                          spacing: 10,
                          runSpacing: 8,
                          alignment: WrapAlignment.spaceBetween,
                          crossAxisAlignment: WrapCrossAlignment.center,
                          children: [
                            _inlineGroup(
                              mac: mac,
                              children: [
                                HomeIcon(
                                  HomeGlyph.lan,
                                  size: 15,
                                  color: local.lanListening
                                      ? tokens.onlineGreen
                                      : tokens.textMuted,
                                ),
                                const SizedBox(width: 8),
                                Text(
                                  '局域网直连',
                                  style: TextStyle(
                                    fontSize: mac ? 12 : 13,
                                    fontWeight: FontWeight.w500,
                                    color: tokens.textPrimary,
                                  ),
                                ),
                                const SizedBox(width: 8),
                                Container(
                                  padding: const EdgeInsets.symmetric(
                                    horizontal: 7,
                                    vertical: 2,
                                  ),
                                  decoration: BoxDecoration(
                                    color: softFill,
                                    borderRadius: BorderRadius.circular(10),
                                  ),
                                  child: Text(
                                    local.lanListening ? '监听中' : '未监听',
                                    style: TextStyle(
                                      fontSize: 11,
                                      color: local.lanListening
                                          ? tokens.onlineGreen
                                          : tokens.textMuted,
                                    ),
                                  ),
                                ),
                                const SizedBox(width: 12),
                                if (local.lanAddress.isNotEmpty)
                                  GestureDetector(
                                    onTap: () {
                                      final ep =
                                          '${local.lanAddress}:${local.lanPort}';
                                      Clipboard.setData(
                                        ClipboardData(text: ep),
                                      );
                                      ctrl.emitToast('已复制局域网直连地址');
                                    },
                                    child: MouseRegion(
                                      cursor: SystemMouseCursors.click,
                                      child: Text(
                                        '${local.lanAddress}:${local.lanPort}',
                                        style: TextStyle(
                                          fontSize: mac ? 12 : 12.5,
                                          fontFeatures: const [
                                            FontFeature.tabularFigures(),
                                          ],
                                          color: tokens.textSecondary,
                                        ),
                                      ),
                                    ),
                                  )
                                else
                                  Text(
                                    '端口 ${local.lanPort}',
                                    style: TextStyle(
                                      fontSize: mac ? 12 : 12.5,
                                      color: tokens.textMuted,
                                    ),
                                  ),
                              ],
                            ),
                            _inlineGroup(
                              mac: mac,
                              children: [
                                Text(
                                  '局域网直连密码',
                                  style: TextStyle(
                                    fontSize: 12,
                                    color: tokens.textSecondary,
                                  ),
                                ),
                                const SizedBox(width: 10),
                                Text(
                                  local.lanPassword.isEmpty
                                      ? (local.lanPasswordPending
                                            ? '生成中…'
                                            : '未生成')
                                      : (_showLanPassword
                                            ? local.lanPassword
                                            : '••••••••'),
                                  style: TextStyle(
                                    fontSize: mac ? 14 : 15,
                                    fontWeight: FontWeight.w600,
                                    letterSpacing: 0.6,
                                    fontFeatures: const [
                                      FontFeature.tabularFigures(),
                                    ],
                                    color: local.lanPassword.isEmpty
                                        ? tokens.textMuted
                                        : tokens.textPrimary,
                                  ),
                                ),
                                const SizedBox(width: 4),
                                if (local.lanPassword.isNotEmpty) ...[
                                  _SubtleIconBtn(
                                    icon: _showLanPassword
                                        ? HomeGlyph.eye
                                        : HomeGlyph.eyeOff,
                                    tooltip: _showLanPassword
                                        ? '隐藏直连密码'
                                        : '显示直连密码',
                                    onTap: () => setState(
                                      () =>
                                          _showLanPassword = !_showLanPassword,
                                    ),
                                  ),
                                  _SubtleIconBtn(
                                    icon: HomeGlyph.copy,
                                    tooltip: '复制局域网直连密码',
                                    onTap: () {
                                      Clipboard.setData(
                                        ClipboardData(text: local.lanPassword),
                                      );
                                      ctrl.emitToast('已复制局域网直连密码');
                                    },
                                  ),
                                ],
                                _SubtleIconBtn(
                                  icon: HomeGlyph.refreshPassword,
                                  tooltip: '刷新局域网直连密码',
                                  enabled:
                                      local.lanAvailable &&
                                      !local.lanPasswordPending,
                                  onTap: ctrl.refreshLanPassword,
                                ),
                                _SubtleIconBtn(
                                  icon: HomeGlyph.edit,
                                  tooltip: '自定义局域网直连密码',
                                  enabled:
                                      local.lanAvailable &&
                                      !local.lanPasswordPending,
                                  onTap: () => _openEditPasswordDialog(
                                    lan: true,
                                    current: local.lanPassword,
                                  ),
                                ),
                              ],
                            ),
                          ],
                        ),
                      ],
                    ],
                  ),
                ),

                SizedBox(height: mac ? 20 : 22),
              ],

              // Lower Card: 远控伙伴设备
              Container(
                padding: mac
                    ? EdgeInsets.fromLTRB(
                        15,
                        12,
                        15,
                        recentIds.isEmpty ? 25 : 15,
                      )
                    : const EdgeInsets.all(22),
                decoration: card,
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text('远控伙伴设备', style: titleStyle),
                    SizedBox(height: mac ? 4 : 6),
                    Text(
                      mac ? '输入设备 ID 或 IP 地址。直连默认使用 52888 端口，也可输入 IP:端口。'
                          : '通过其他设备的【设备 ID】及【访问密码】启动远程控制',
                      style: TextStyle(
                        fontSize: mac ? 12 : 12.5,
                        height: mac ? 1.4 : null,
                        color: lightMac
                            ? const Color(0xFF666666)
                            : tokens.textSecondary,
                      ),
                    ),
                    Container(
                      height: 1,
                      margin: mac
                          ? const EdgeInsets.only(top: 11, bottom: 27)
                          : const EdgeInsets.symmetric(vertical: 16),
                      color: rule,
                    ),
                    Text(
                      mac ? '伙伴的设备 ID 或 IP 地址' : '伙伴的设备 ID',
                      style: TextStyle(
                        fontSize: mac ? 12 : 12.5,
                        height: mac ? 1.4 : null,
                        color: mac ? tokens.textPrimary : tokens.textSecondary,
                      ),
                    ),
                    SizedBox(height: mac ? 1 : 10),
                    _partnerControls(
                      mac: mac,
                      input: ConstrainedBox(
                        constraints: BoxConstraints(maxWidth: 260),
                        child: ShadPopover(
                          controller: _historyPopoverCtrl,
                          anchor: const ShadAnchorAuto(offset: Offset(0, 6)),
                          popover: (_) {
                            Widget option(DeviceEntry d) =>
                                _HistoryDeviceOptionRow(
                                  device: d,
                                  onTap: () {
                                    _partnerCtrl.text = d.id;
                                    setState(() {});
                                    _historyPopoverCtrl.hide();
                                  },
                                );
                            final isDark =
                                ShadTheme.of(context).brightness ==
                                Brightness.dark;
                            return Container(
                              width: 260,
                              padding: const EdgeInsets.symmetric(vertical: 5),
                              decoration: BoxDecoration(
                                color: isDark
                                    ? tokens.pillBg
                                    : const Color(0xFFFFFFFF),
                                borderRadius: farlinkPanelRadius,
                                border: Border.all(color: tokens.border),
                                boxShadow: const [
                                  BoxShadow(
                                    color: Color(0x1C000000),
                                    blurRadius: 16,
                                    offset: Offset(0, 6),
                                  ),
                                ],
                              ),
                              child: recentIds.isEmpty
                                  ? Padding(
                                      padding: const EdgeInsets.all(10),
                                      child: Text(
                                        '暂无历史设备',
                                        style: TextStyle(
                                          fontSize: 12,
                                          color: tokens.textMuted,
                                        ),
                                      ),
                                    )
                                  : mac
                                  ? ConstrainedBox(
                                      constraints: const BoxConstraints(
                                        maxHeight: 224,
                                      ),
                                      child: ListView.builder(
                                        primary: false,
                                        padding: EdgeInsets.zero,
                                        shrinkWrap: true,
                                        itemCount: recentIds.length,
                                        itemBuilder: (_, i) =>
                                            option(recentIds[i]),
                                      ),
                                    )
                                  : Column(
                                      mainAxisSize: MainAxisSize.min,
                                      children: [
                                        for (final d in recentIds) option(d),
                                      ],
                                    ),
                            );
                          },
                          child: ShadInput(
                            controller: _partnerCtrl,
                            placeholder: Text(mac ? '请输入设备 ID 或 IP 地址' : '请输入设备 ID'),
                            style: mac ? const TextStyle(fontSize: 13) : null,
                            placeholderStyle: mac
                                ? TextStyle(
                                    fontSize: 13,
                                    color: tokens.textMuted,
                                  )
                                : null,
                            padding: mac
                                ? const EdgeInsets.fromLTRB(6, 3, 3, 3)
                                : null,
                            decoration: mac
                                ? _macInputDecoration(tokens)
                                : null,
                            onChanged: (_) => setState(() {}),
                            onSubmitted: submit,
                            trailing: GestureDetector(
                              behavior: mac ? HitTestBehavior.opaque : null,
                              onTap: _historyPopoverCtrl.toggle,
                              child: MouseRegion(
                                cursor: SystemMouseCursors.click,
                                child: Container(
                                  width: mac ? 18 : 22,
                                  height: mac ? 18 : 22,
                                  margin: mac ? const EdgeInsets.all(2) : null,
                                  decoration: BoxDecoration(
                                    color: lightMac
                                        ? const Color(0xFFF5F5F5)
                                        : tokens.softButtonBg,
                                    borderRadius: BorderRadius.circular(5),
                                  ),
                                  child: Center(
                                    child: HomeIcon(
                                      HomeGlyph.down,
                                      size: 13,
                                      color: tokens.textSecondary,
                                      semanticLabel: '历史设备',
                                    ),
                                  ),
                                ),
                              ),
                            ),
                          ),
                        ),
                      ),
                      connect: GestureDetector(
                        behavior: mac ? HitTestBehavior.opaque : null,
                        onTap: canConnect
                            ? () => submit(_partnerCtrl.text)
                            : null,
                        child: MouseRegion(
                          cursor: canConnect
                              ? SystemMouseCursors.click
                              : MouseCursor.defer,
                          child: AnimatedContainer(
                            duration: farlinkButtonFeedback,
                            height: mac ? null : 36,
                            margin: mac
                                ? const EdgeInsets.symmetric(vertical: 4)
                                : null,
                            padding: mac
                                ? const EdgeInsets.symmetric(
                                    horizontal: 27,
                                    vertical: 5,
                                  )
                                : const EdgeInsets.symmetric(horizontal: 26),
                            alignment: mac ? null : Alignment.center,
                            decoration: BoxDecoration(
                              color: canConnect ? tokens.brandBlue : softFill,
                              borderRadius: mac
                                  ? BorderRadius.circular(6)
                                  : farlinkButtonRadius,
                            ),
                            child: Text(
                              '连接',
                              style: TextStyle(
                                fontSize: 13,
                                height: mac ? 18 / 13 : null,
                                fontWeight: FontWeight.w500,
                                color: canConnect
                                    ? tokens.onBrand
                                    : tokens.textMuted,
                              ),
                            ),
                          ),
                        ),
                      ),
                      direct: _SoftActionButton(
                        label: 'IP 直连',
                        mac: mac,
                        onTap: widget.onOpenLanConnect,
                      ),
                    ),
                    if (_suggestedPartner case final id?)
                      Padding(
                        padding: const EdgeInsets.only(top: 10),
                        child: ShadButton.outline(
                          size: ShadButtonSize.sm,
                          height: mac ? 0 : null,
                          padding: mac
                              ? const EdgeInsets.symmetric(
                                  horizontal: 12,
                                  vertical: 8,
                                )
                              : null,
                          onPressed: () => setState(() {
                            _partnerCtrl.text = id;
                            _suggestedPartner = null;
                          }),
                          child: mac
                              ? Flexible(
                                  child: Text('使用剪贴板中的设备 ID ${_formatId(id)}'),
                                )
                              : Text('使用剪贴板中的设备 ID ${_formatId(id)}'),
                        ),
                      ),
                    if (recentIds.isNotEmpty) ...[
                      const SizedBox(height: 16),
                      Text(
                        '最近连接',
                        style: TextStyle(fontSize: 12, color: tokens.textMuted),
                      ),
                      const SizedBox(height: 8),
                      Wrap(
                        spacing: 8,
                        runSpacing: 8,
                        children: [
                          for (final d in recentIds.take(6))
                            GestureDetector(
                              onTap: () => widget.onConnectPartner(d.id),
                              child: MouseRegion(
                                cursor: SystemMouseCursors.click,
                                child: Container(
                                  padding: const EdgeInsets.symmetric(
                                    horizontal: 10,
                                    vertical: 6,
                                  ),
                                  decoration: BoxDecoration(
                                    color: softFill,
                                    borderRadius: mac
                                        ? BorderRadius.circular(5)
                                        : farlinkButtonRadius,
                                    border: Border.all(
                                      color: mac ? rule : tokens.border,
                                    ),
                                  ),
                                  child: _inlineGroup(
                                    mac: mac,
                                    children: [
                                      Container(
                                        width: 6,
                                        height: 6,
                                        decoration: BoxDecoration(
                                          shape: BoxShape.circle,
                                          color: d.online
                                              ? tokens.onlineGreen
                                              : tokens.tileGray,
                                        ),
                                      ),
                                      const SizedBox(width: 6),
                                      Text(
                                        d.displayName.isNotEmpty
                                            ? d.displayName
                                            : _formatId(d.id),
                                        style: TextStyle(
                                          fontSize: 12,
                                          fontWeight: FontWeight.w500,
                                          color: tokens.textPrimary,
                                        ),
                                      ),
                                      const SizedBox(width: 6),
                                      Text(
                                        _formatId(d.id),
                                        style: TextStyle(
                                          fontSize: 11.5,
                                          fontFeatures: const [
                                            FontFeature.tabularFigures(),
                                          ],
                                          color: tokens.textMuted,
                                        ),
                                      ),
                                    ],
                                  ),
                                ),
                              ),
                            ),
                        ],
                      ),
                    ],
                  ],
                ),
              ),
            ],
          ),
        ),
      ),
    );

    if (WindowsHome.enabled && !state.mobileViewer) {
      return LayoutBuilder(
        builder: (context, box) {
          final gap = WindowsHome.gutter(box.maxWidth);
          return scrollView(EdgeInsets.fromLTRB(gap, 0, gap, 36));
        },
      );
    }
    if (!mac) {
      return scrollView(
        state.mobileViewer
            ? const EdgeInsets.all(16)
            : const EdgeInsets.fromLTRB(38, 26, 38, 36),
      );
    }
    return LayoutBuilder(
      builder: (context, box) {
        final inset = ((box.maxWidth - 600) / 2).clamp(12.0, 40.0);
        return scrollView(EdgeInsets.fromLTRB(inset, 25, inset, 36));
      },
    );
  }
}

Widget _deviceHeader({
  required bool mac,
  required Widget title,
  required Widget badge,
  required Widget label,
  required Widget toggle,
}) {
  if (!mac) {
    return Row(
      children: [
        title,
        const SizedBox(width: 10),
        badge,
        const Spacer(),
        label,
        const SizedBox(width: 10),
        toggle,
      ],
    );
  }
  return Wrap(
    alignment: WrapAlignment.spaceBetween,
    crossAxisAlignment: WrapCrossAlignment.center,
    spacing: 16,
    runSpacing: 8,
    children: [
      Wrap(
        spacing: 10,
        crossAxisAlignment: WrapCrossAlignment.center,
        children: [title, badge],
      ),
      Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Flexible(child: label),
          const SizedBox(width: 4),
          // Paint a 36 × 16 track while retaining the 44 × 24 hit target.
          Transform.scale(
            scaleX: 36 / 44,
            scaleY: 16 / 24,
            alignment: Alignment.centerRight,
            transformHitTests: false,
            child: toggle,
          ),
        ],
      ),
    ],
  );
}

List<Widget> _passwordLine({
  required bool mac,
  required bool narrow,
  required Widget value,
  required List<Widget> actions,
  required Widget share,
}) {
  if (mac) {
    return [
      SizedBox(
        width: double.infinity,
        child: Wrap(
          alignment: WrapAlignment.spaceBetween,
          crossAxisAlignment: WrapCrossAlignment.center,
          spacing: 8,
          runSpacing: 4,
          children: [
            value,
            Wrap(children: actions),
            share,
          ],
        ),
      ),
    ];
  }
  return [
    Row(
      children: [
        Expanded(child: value),
        ...actions,
        if (!narrow) ...[const SizedBox(width: 10), share],
      ],
    ),
    if (narrow) ...[const SizedBox(height: 10), share],
  ];
}

Widget _inlineGroup({required bool mac, required List<Widget> children}) {
  if (!mac) return Row(mainAxisSize: MainAxisSize.min, children: children);
  return Wrap(
    crossAxisAlignment: WrapCrossAlignment.center,
    runSpacing: 4,
    children: children,
  );
}

ShadDecoration _macInputDecoration(FarlinkTokens tokens) {
  // Keep the full 40 pt input target around the compact field and focus ring.
  const inset = EdgeInsets.symmetric(vertical: 5);
  return ShadDecoration(
    color: tokens.workspaceBg,
    border: ShadBorder(radius: BorderRadius.circular(7)),
    secondaryBorder: const ShadBorder(padding: inset),
    secondaryFocusedBorder: ShadBorder(
      padding: inset,
      radius: BorderRadius.circular(8),
      offset: 2,
    ),
  );
}

Widget _partnerControls({
  required bool mac,
  required Widget input,
  required Widget connect,
  required Widget direct,
}) {
  if (!mac) {
    return Row(
      children: [
        Flexible(child: input),
        const SizedBox(width: 14),
        connect,
        const SizedBox(width: 10),
        direct,
      ],
    );
  }
  return Wrap(
    spacing: 40,
    runSpacing: 4,
    crossAxisAlignment: WrapCrossAlignment.center,
    children: [
      input,
      connect,
    ],
  );
}

class _HistoryDeviceOptionRow extends StatefulWidget {
  const _HistoryDeviceOptionRow({required this.device, required this.onTap});

  final DeviceEntry device;
  final VoidCallback onTap;

  @override
  State<_HistoryDeviceOptionRow> createState() =>
      _HistoryDeviceOptionRowState();
}

class _HistoryDeviceOptionRowState extends State<_HistoryDeviceOptionRow> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final d = widget.device;
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: widget.onTap,
        child: Container(
          height: 32,
          margin: const EdgeInsets.symmetric(horizontal: 5),
          padding: const EdgeInsets.symmetric(horizontal: 8),
          decoration: BoxDecoration(
            color: _hovered
                ? tokens.sidebarHoverBg
                : tokens.sidebarHoverBg.withValues(alpha: 0),
            borderRadius: farlinkCompactButtonRadius,
          ),
          alignment: Alignment.centerLeft,
          child: Row(
            children: [
              Expanded(
                child: Text(
                  d.displayName,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 12.5, color: tokens.textPrimary),
                ),
              ),
              Text(
                d.id,
                style: TextStyle(
                  fontSize: 11.5,
                  fontFeatures: const [FontFeature.tabularFigures()],
                  color: tokens.textMuted,
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _SignalBadge extends StatelessWidget {
  const _SignalBadge({required this.local, required this.tokens});

  final LocalDeviceState local;
  final FarlinkTokens tokens;

  @override
  Widget build(BuildContext context) {
    final online = local.signalConnected;
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 3),
      decoration: BoxDecoration(
        color: tokens.softButtonBg,
        borderRadius: BorderRadius.circular(10),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Container(
            width: 6,
            height: 6,
            decoration: BoxDecoration(
              shape: BoxShape.circle,
              color: online ? tokens.onlineGreen : tokens.danger,
            ),
          ),
          const SizedBox(width: 5),
          Text(
            online
                ? (local.selfHosted ? '信令已连接 (自建)' : '信令已连接')
                : '信令未连接',
            style: TextStyle(
              fontSize: 11,
              fontWeight: FontWeight.w500,
              color: online ? tokens.textSecondary : tokens.danger,
            ),
          ),
        ],
      ),
    );
  }
}

class _SubtleIconBtn extends StatefulWidget {
  const _SubtleIconBtn({
    required this.icon,
    required this.onTap,
    required this.tooltip,
    this.enabled = true,
  });

  final HomeGlyph icon;
  final VoidCallback onTap;
  final String tooltip;
  final bool enabled;

  @override
  State<_SubtleIconBtn> createState() => _SubtleIconBtnState();
}

class _SubtleIconBtnState extends State<_SubtleIconBtn> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isEye = widget.icon == HomeGlyph.eye || widget.icon == HomeGlyph.eyeOff;
    final iconSize = switch (widget.icon) {
      HomeGlyph.eye || HomeGlyph.eyeOff => 21.0,
      HomeGlyph.copy => 15.0,
      _ => 18.0,
    };
    final child = MouseRegion(
      cursor: widget.enabled ? SystemMouseCursors.click : MouseCursor.defer,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.enabled ? widget.onTap : null,
        child: AnimatedContainer(
          duration: farlinkButtonFeedback,
          width: 25,
          height: 25,
          alignment: Alignment.center,
          decoration: BoxDecoration(
            color: widget.enabled && _hovered
                ? tokens.softButtonBg
                : tokens.softButtonBg.withValues(alpha: 0),
            borderRadius: farlinkCompactButtonRadius,
          ),
          child: HomeIcon(
            widget.icon,
            size: iconSize,
            semanticLabel: widget.tooltip,
            color: widget.enabled
                ? (_hovered || isEye ? tokens.textPrimary : tokens.textSecondary)
                : tokens.textMuted.withValues(alpha: 0.45),
          ),
        ),
      ),
    );
    return ShadTooltip(builder: (_) => Text(widget.tooltip), child: child);
  }
}

class _SoftActionButton extends StatefulWidget {
  const _SoftActionButton({
    required this.label,
    required this.onTap,
    required this.mac,
  });

  final bool mac;
  final String label;
  final VoidCallback onTap;

  @override
  State<_SoftActionButton> createState() => _SoftActionButtonState();
}

class _SoftActionButtonState extends State<_SoftActionButton> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final mac = widget.mac;
    final lightMac =
        mac && ShadTheme.of(context).brightness == Brightness.light;
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: mac ? HitTestBehavior.opaque : null,
        onTap: widget.onTap,
        child: AnimatedContainer(
          duration: farlinkButtonFeedback,
          height: mac ? null : 34,
          margin: mac ? const EdgeInsets.all(4) : null,
          padding: mac
              ? const EdgeInsets.symmetric(horizontal: 10, vertical: 4)
              : const EdgeInsets.symmetric(horizontal: 14),
          alignment: mac ? null : Alignment.center,
          decoration: BoxDecoration(
            color: lightMac
                ? (_hovered ? const Color(0xFFE2E2E2) : const Color(0xFFEDEDED))
                : (_hovered ? tokens.softButtonHoverBg : tokens.softButtonBg),
            borderRadius: mac ? BorderRadius.circular(6) : farlinkButtonRadius,
          ),
          child: Text(
            widget.label,
            style: TextStyle(
              fontSize: 12.5,
              height: mac ? 1.44 : null,
              fontWeight: FontWeight.w500,
              color: tokens.textPrimary,
            ),
          ),
        ),
      ),
    );
  }
}

class _AccessPasswordDialog extends StatefulWidget {
  const _AccessPasswordDialog({required this.lan, required this.current});
  final bool lan;
  final String current;
  @override
  State<_AccessPasswordDialog> createState() => _AccessPasswordDialogState();
}

class _AccessPasswordDialogState extends State<_AccessPasswordDialog> {
  final _password = TextEditingController();

  @override
  void dispose() {
    _password.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final text = _password.text;
    final valid = isValidFarlinkAccessPassword(text);
    final save = valid && text != widget.current;
    void submit() {
      if (save) Navigator.of(context).pop(text);
    }
    return FormDialog(
      title: Text(widget.lan ? '修改局域网直连密码' : '修改访问密码'),
      actions: [
        ShadButton(
          enabled: save, onPressed: save ? submit : null,
          backgroundColor: save ? tokens.brandBlue : tokens.textMuted,
          child: const Text('保存'),
        ),
        ShadButton.outline(onPressed: () => Navigator.of(context).pop(), child: const Text('取消')),
      ],
      child: Column(mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch, spacing: 8, children: [
          PasswordInput(controller: _password, autofocus: true,
            placeholder: const Text('新密码'), onChanged: (_) => setState(() {}),
            onSubmitted: (_) => submit()),
          if (!valid && text.isNotEmpty)
            Text('请使用 6–64 位可见 ASCII 字符，不能包含 @', style: TextStyle(color: tokens.danger)),
          if (valid && !save) Text('与当前密码相同', style: TextStyle(color: tokens.textMuted)),
        ]),
    );
  }
}

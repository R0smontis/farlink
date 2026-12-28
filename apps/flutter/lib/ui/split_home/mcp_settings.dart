import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/mcp/desktop_setup.dart';
import '../../theme/farlink_theme.dart';
import 'windows_home_layout.dart';

/// Registration instructions only. Grants belong to the remote window and
/// must always be reviewed against the current device and media session.
class McpSettings extends ConsumerStatefulWidget {
  const McpSettings({super.key});

  @override
  ConsumerState<McpSettings> createState() => _McpSettingsState();
}

class _McpSettingsState extends ConsumerState<McpSettings> {
  bool _json = false;
  String? _feedback;
  Timer? _reset;

  @override
  void dispose() {
    _reset?.cancel();
    super.dispose();
  }

  Future<void> _copy(String value) async {
    final format = _json;
    String message;
    try {
      await Clipboard.setData(ClipboardData(text: value));
      message = '已复制';
    } on PlatformException {
      message = '复制失败，请重试';
    } on MissingPluginException {
      message = '复制失败，请重试';
    }
    if (!mounted || _json != format) return;
    _reset?.cancel();
    setState(() => _feedback = message);
    _reset = Timer(const Duration(seconds: 2), () {
      if (mounted) setState(() => _feedback = null);
    });
  }

  @override
  Widget build(BuildContext context) {
    final setup = ref.watch(mcpSetupProvider);
    final t = FarlinkTokens.of(context);
    final windows = WindowsHome.enabled;
    final secondary = TextStyle(
      fontSize: 12,
      height: 1.55,
      color: t.textSecondary,
    );
    final primary = TextStyle(
      fontSize: 14,
      height: 1.45,
      fontWeight: FontWeight.w600,
      color: t.textPrimary,
    );

    Widget step(int number, String title, String detail, {Widget? body}) =>
        Container(
          padding: const EdgeInsets.fromLTRB(18, 15, 18, 15),
          decoration: BoxDecoration(
            color: windows ? WindowsHome.card(t) : t.cardBg,
            borderRadius: windows ? WindowsHome.cardRadius : farlinkPanelRadius,
            border: Border.all(color: t.border),
          ),
          child: Row(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Container(
                width: 24,
                height: 24,
                alignment: Alignment.center,
                decoration: BoxDecoration(
                  color: t.keycapBg,
                  shape: BoxShape.circle,
                ),
                child: Text(
                  '$number',
                  style: primary.copyWith(color: t.keycapText, fontSize: 13),
                ),
              ),
              const SizedBox(width: 14),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(title, style: primary),
                    const SizedBox(height: 4),
                    Text(detail, style: secondary),
                    if (body != null) ...[const SizedBox(height: 12), body],
                  ],
                ),
              ),
            ],
          ),
        );

    Widget format(bool json, String label) => Semantics(
      selected: json == _json,
      child: ShadButton.ghost(
        height: 26,
        padding: const EdgeInsets.symmetric(horizontal: 11),
        foregroundColor: _json == json ? t.keycapText : t.textSecondary,
        backgroundColor: _json == json ? t.keycapBg : const Color(0x00000000),
        onPressed: () => setState(() {
          _json = json;
          _feedback = null;
        }),
        child: Text(label, style: const TextStyle(fontSize: 12)),
      ),
    );

    Widget instructions(McpDesktopSetup setup) {
      final value = _json ? setup.json : setup.command;
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              Expanded(
                child: Wrap(
                  spacing: 4,
                  runSpacing: 4,
                  children: [
                    format(false, 'Codex CLI'),
                    format(true, '通用 JSON'),
                  ],
                ),
              ),
              ShadButton(
                key: const ValueKey('mcp-copy'),
                height: 28,
                padding: const EdgeInsets.symmetric(horizontal: 12),
                onPressed: () => unawaited(_copy(value)),
                leading: Icon(
                  _feedback == '已复制' ? LucideIcons.check : LucideIcons.copy,
                  color: t.onBrand,
                  size: 14,
                ),
                child: Text(
                  _feedback ?? (_json ? '复制配置' : '复制命令'),
                  style: const TextStyle(fontSize: 12),
                ),
              ),
            ],
          ),
          const SizedBox(height: 10),
          Text(
            _json
                ? '将 farlink 条目加入助手的 mcpServers 配置，保留已有服务。'
                : '在${setup.shell}中运行下方命令，然后在 Codex 中新建对话。',
            style: secondary,
          ),
          const SizedBox(height: 8),
          Container(
            padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 9),
            decoration: BoxDecoration(
              color: windows ? WindowsHome.workspace(t) : t.workspaceBg,
              borderRadius: farlinkFieldRadius,
              border: Border.all(color: t.separator),
            ),
            child: Text(
              value,
              key: const ValueKey('mcp-config'),
              style: TextStyle(
                fontFamily: windows ? 'Consolas' : 'Menlo',
                fontFamilyFallback: farlinkFontFamilyFallback(),
                fontSize: 12,
                height: 1.5,
                color: t.textPrimary,
              ),
            ),
          ),
        ],
      );
    }

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      spacing: windows ? 4 : 10,
      children: [
        step(
          1,
          '连接 AI 助手',
          '在主控电脑安装 Node.js 22 或更高版本。桌面操作和文件互传直接使用 Farlink。',
          body: setup != null
              ? instructions(setup)
              : Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      '未找到随应用安装的 server.mjs。请安装完整的 Farlink 桌面版后重新检测。',
                      style: secondary.copyWith(color: t.warning),
                    ),
                    const SizedBox(height: 8),
                    ShadButton.outline(
                      height: 28,
                      onPressed: () => ref.invalidate(mcpSetupProvider),
                      child: const Text('重新检测'),
                    ),
                  ],
                ),
        ),
        step(2, '进入远控窗口', '连接目标设备。看到画面后，对助手说「用 Farlink 申请仅查看权限，并告诉我配对码」。'),
        step(
          3,
          '核对配对码并授权',
          '在远控画面顶部点击「MCP · 审核」。确认设备和六位配对码一致后，选择权限和时长（5、15 或 30 分钟）。可随时暂停或撤销。',
        ),
        Padding(
          padding: const EdgeInsets.only(top: 7),
          child: Text(
            '需要读取控件、列出应用或管理任务时，请让助手申请「桌面与任务」权限。'
            '文件操作需同时勾选文件授权，并在这次连接中打开文件互传。\n\n'
            '如需命令输出，可在配对时填写本机已验证的 OpenSSH 主机别名。'
            '请先确认该配置能以密钥或证书免交互连接目标。留空时不会启用 SSH。\n\n'
            '仅查看也会分享画面。键鼠可操作终端。终端和 SSH 工具逐条确认，暂停或撤销会关闭 SSH 连接。',
            style: secondary,
          ),
        ),
      ],
    );
  }
}

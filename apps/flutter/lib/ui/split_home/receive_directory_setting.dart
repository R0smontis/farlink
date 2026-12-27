import 'dart:io';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'windows_home_layout.dart';

typedef _DirectoryOpener = Future<bool> Function(
  String path,
  bool Function() stillSaved,
);

final _configuredPath = farlinkControllerProvider.select(
  (state) => state.configuredReceiveDirectory,
);

final receiveDirectoryOpenerProvider = Provider<_DirectoryOpener>(
  (_) => _openDirectory,
);

// This is the existing explicit folder action, not a chooser, authorization
// grant, or transfer. Don't open a draft or guess the native default path.
Future<bool> _openDirectory(String path, bool Function() stillSaved) async {
  try {
    if (!stillSaved()) return false;
    final folder = Directory(path).absolute;
    if (!await folder.exists() || !stillSaved()) return false;
    final program = Platform.isWindows
        ? 'explorer.exe'
        : Platform.isMacOS
        ? 'open'
        : 'xdg-open';
    await Process.start(program, [
      folder.path,
    ], mode: ProcessStartMode.detached);
    return true;
  } on Exception {
    return false;
  }
}

class ReceiveDirectorySetting extends ConsumerStatefulWidget {
  const ReceiveDirectorySetting({super.key});

  @override
  ConsumerState<ReceiveDirectorySetting> createState() =>
      _ReceiveDirectorySettingState();
}

class _ReceiveDirectorySettingState
    extends ConsumerState<ReceiveDirectorySetting> {
  final _draft = TextEditingController();
  String? _original;
  String? _feedback;
  bool _opening = false;

  String? get _saved => ref.read(_configuredPath);

  @override
  void dispose() {
    _draft.dispose();
    super.dispose();
  }

  void _edit() {
    final saved = _saved;
    if (saved == null) return;
    _draft.text = saved;
    setState(() {
      _original = saved;
      _feedback = null;
    });
  }

  void _cancel() {
    setState(() {
      _original = null;
      _feedback = null;
    });
  }

  void _save() {
    final original = _original;
    if (original == null) return;
    // Reopening and saving an unchanged path must not rewrite it.
    final text = _draft.text;
    final path = text == original ? original : text.trim();
    final result = ref
        .read(farlinkControllerProvider.notifier)
        .saveReceiveDirectory(path, expected: original);
    setState(() {
      if (result == ReceiveDirectoryResult.saved) _original = null;
      _feedback = switch (result) {
        ReceiveDirectoryResult.saved => null,
        ReceiveDirectoryResult.unavailable => '当前客户端未提供接收目录设置',
        ReceiveDirectoryResult.changed => '已保存的目录已更新，请取消后重新编辑',
        ReceiveDirectoryResult.invalidDirectory => '接收目录不存在或不可访问',
        ReceiveDirectoryResult.rejected => '无法保存接收目录',
        ReceiveDirectoryResult.unconfirmed => '桌面核心未确认保存，请核对当前目录',
      };
    });
  }

  Future<void> _openSaved() async {
    final path = _saved;
    if (path == null || path.isEmpty || _opening) return;
    setState(() {
      _opening = true;
      _feedback = null;
    });
    bool stillSaved() => mounted && _saved == path;
    final ok = await ref.read(receiveDirectoryOpenerProvider)(path, stillSaved);
    if (!mounted) return;
    setState(() {
      _opening = false;
      if (!ok && _saved == path) _feedback = '无法打开已保存的接收目录';
    });
  }

  @override
  Widget build(BuildContext context) {
    ref.listen(_configuredPath, (_, next) {
      if (next == null && _original != null) _cancel();
    });
    final saved = ref.watch(_configuredPath);
    final tokens = FarlinkTokens.of(context);
    final editing = saved != null && _original != null;
    final changed = editing && _original != saved;
    final description = switch (saved) {
      null => '当前客户端未提供接收目录设置',
      '' => '默认接收目录',
      final path => path,
    };
    final feedback = changed ? '已保存的目录已更新，请取消后重新编辑' : _feedback;
    final windows = WindowsHome.enabled;
    return Container(
      constraints: windows ? const BoxConstraints(minHeight: 70) : null,
      padding: windows
          ? const EdgeInsets.fromLTRB(19, 14, 15, 14)
          : const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              HomeIcon(HomeGlyph.folder, size: windows ? 22 : 18),
              SizedBox(width: windows ? 18 : 14),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      '传输文件存储路径',
                      style: TextStyle(
                        fontSize: windows ? 14 : 13.5,
                        fontWeight: FontWeight.w500,
                        color: tokens.textPrimary,
                      ),
                    ),
                    const SizedBox(height: 3),
                    Text(
                      description,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(fontSize: 12, color: tokens.textMuted),
                    ),
                  ],
                ),
              ),
              const SizedBox(width: 8),
              Semantics(
                label: '编辑接收目录',
                button: true,
                child: ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  width: 30,
                  height: 30,
                  padding: EdgeInsets.zero,
                  onPressed: saved != null && !editing ? _edit : null,
                  child: HomeIcon(
                    HomeGlyph.edit,
                    size: 15,
                    color: tokens.textSecondary,
                  ),
                ),
              ),
              const SizedBox(width: 4),
              Semantics(
                label: '打开已保存的接收目录',
                button: true,
                child: ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  width: 30,
                  height: 30,
                  padding: EdgeInsets.zero,
                  onPressed: saved?.isNotEmpty == true && !_opening
                      ? _openSaved
                      : null,
                  child: HomeIcon(
                    HomeGlyph.openFolder,
                    width: 28,
                    size: 22,
                    color: tokens.textSecondary,
                  ),
                ),
              ),
            ],
          ),
          if (editing) ...[
            const SizedBox(height: 10),
            ShadInput(
              controller: _draft,
              placeholder: const Text('输入接收文件目录路径'),
            ),
            const SizedBox(height: 6),
            Align(
              alignment: Alignment.centerRight,
              child: Wrap(
                spacing: 8,
                crossAxisAlignment: WrapCrossAlignment.center,
                children: [
                  Text('留空恢复默认目录', style: TextStyle(color: tokens.textMuted)),
                  ShadButton.outline(
                    size: ShadButtonSize.sm,
                    onPressed: _cancel,
                    child: const Text('取消'),
                  ),
                  ShadButton(
                    size: ShadButtonSize.sm,
                    onPressed: changed ? null : _save,
                    child: const Text('保存路径'),
                  ),
                ],
              ),
            ),
          ],
          if (feedback != null && saved != null) ...[
            const SizedBox(height: 8),
            Text(feedback, style: TextStyle(color: tokens.danger)),
          ],
        ],
      ),
    );
  }
}

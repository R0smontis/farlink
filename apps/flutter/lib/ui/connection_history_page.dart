import 'dart:async';

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../core/connection_history_store.dart';
import '../theme/farlink_theme.dart';
import 'split_home/device_sessions.dart' show SessionElapsed;
import 'widgets/home_spinner.dart';
import 'widgets/mobile_page_route.dart';
import 'widgets/windows_fluent.dart';

bool get _windows => defaultTargetPlatform == TargetPlatform.windows;
bool get _mobile =>
    defaultTargetPlatform == TargetPlatform.android ||
    defaultTargetPlatform == TargetPlatform.iOS;
const _digits = [FontFeature.tabularFigures()];
const _directions = ['全部', '主控', '被控'];

String _two(int n) => n.toString().padLeft(2, '0');

String _time(int epoch, {int? relativeTo}) {
  final t = DateTime.fromMillisecondsSinceEpoch(epoch);
  final clock = '${_two(t.hour)}:${_two(t.minute)}:${_two(t.second)}';
  if (relativeTo != null) {
    final start = DateTime.fromMillisecondsSinceEpoch(relativeTo);
    if (start.year == t.year && start.month == t.month && start.day == t.day) {
      return clock;
    }
  }
  return '${t.year}-${_two(t.month)}-${_two(t.day)} $clock';
}

class ConnectionHistoryPage extends StatefulWidget {
  const ConnectionHistoryPage({
    super.key,
    required this.store,
    required this.onClose,
    this.standalone = false,
  });

  final bool standalone;
  final ConnectionHistoryStore store;
  final VoidCallback onClose;

  @override
  State<ConnectionHistoryPage> createState() => _ConnectionHistoryPageState();
}

class _ConnectionHistoryPageState extends State<ConnectionHistoryPage> {
  final _query = TextEditingController();
  int _direction = 0;
  bool _confirm = false;
  ConnectionHistoryEntry? _deleting;
  bool get _filtered => _direction != 0 || _query.text.trim().isNotEmpty;

  @override
  void dispose() {
    _query.dispose();
    super.dispose();
  }

  void _requestDelete([ConnectionHistoryEntry? row]) {
    FocusScope.of(context).unfocus();
    setState(() {
      _deleting = row;
      _confirm = true;
    });
  }

  void _cancel() => setState(() => _confirm = false);

  void _delete() {
    final row = _deleting;
    _cancel();
    unawaited(row == null ? widget.store.clear() : widget.store.delete(row));
  }

  @override
  Widget build(BuildContext context) {
    final content = CallbackShortcuts(
      bindings: {
        const SingleActivator(LogicalKeyboardKey.escape): _confirm
            ? _cancel
            : widget.onClose,
      },
      child: FocusScope(
        autofocus: true,
        child: PopScope(
          canPop: !_confirm,
          onPopInvokedWithResult: (didPop, _) {
            if (!didPop && _confirm) _cancel();
          },
          child: Stack(
            fit: StackFit.expand,
            children: [
              ExcludeFocus(
                excluding: _confirm,
                child: ExcludeSemantics(
                  excluding: _confirm,
                  child: ListenableBuilder(
                    listenable: Listenable.merge([widget.store, _query]),
                    builder: (context, _) => _body(context),
                  ),
                ),
              ),
              // Keep confirmation in this subtree so lock/scope invalidation
              // also removes its device name and any outstanding action.
              if (_confirm) ...[
                ModalBarrier(
                  color: const Color(0x66000000),
                  onDismiss: _cancel,
                  semanticsLabel: '取消',
                ),
                _confirmation(context),
              ],
            ],
          ),
        ),
      ),
    );
    return _windows ? WindowsFluent(child: content) : content;
  }

  Widget _body(BuildContext context) {
    final t = FarlinkTokens.of(context);
    final store = widget.store;
    final rows = store.rows
        .where((entry) => entry.matches(_query.text, _direction))
        .toList();
    final clear = store.canClear ? () => _requestDelete() : null;
    final clearButton = _windows
        ? fluent.Button(onPressed: clear, child: const Text('清空记录'))
        : ShadButton.ghost(
            onPressed: clear,
            padding: const EdgeInsets.symmetric(horizontal: 10),
            child: const Text('清空记录'),
          );
    final body = LayoutBuilder(
      builder: (context, constraints) {
        final scale = MediaQuery.textScalerOf(context).scale(14) / 14;
        final wide =
            !_mobile && constraints.maxWidth >= 780 * scale.clamp(1, 2);
        final inline =
            constraints.maxWidth >=
            (widget.standalone ? 680 : 560) * scale.clamp(1, 2);
        final search = Row(
          children: [
            Expanded(child: _search(t)),
            if (widget.standalone) ...[const SizedBox(width: 12), clearButton],
          ],
        );
        final online = rows.where((row) => row.end == null).length;
        final count =
            '${_filtered ? '匹配' : '共'} ${rows.length} 条'
            '${online == 0 ? '' : ' · $online 条在线'}';
        final note = store.warning.isNotEmpty
            ? store.warning
            : store.preview
            ? '预览数据 · 不写入本机'
            : '仅在本机保留最近 ${ConnectionHistoryStore.limit} 条记录';
        final summary = Padding(
          padding: EdgeInsets.symmetric(
            horizontal: wide ? 24 : 16,
            vertical: 10,
          ),
          child: DefaultTextStyle.merge(
            style: TextStyle(fontSize: 12, color: t.textSecondary),
            child: Wrap(
              alignment: WrapAlignment.spaceBetween,
              spacing: 10,
              runSpacing: 4,
              children: [
                Text(count),
                Text(
                  note,
                  style: store.warning.isEmpty
                      ? null
                      : TextStyle(color: t.warning),
                ),
              ],
            ),
          ),
        );
        final controls = Padding(
          padding: EdgeInsets.fromLTRB(
            wide ? 24 : 16,
            12,
            wide ? 24 : 16,
            wide ? 16 : 0,
          ),
          child: inline
              ? Row(
                  children: [
                    SizedBox(width: 230, child: _filters(t)),
                    const Spacer(),
                    SizedBox(
                      width: widget.standalone ? 370 : 252,
                      child: search,
                    ),
                  ],
                )
              : Column(
                  children: [search, const SizedBox(height: 10), _filters(t)],
                ),
        );
        final list = CustomScrollView(
          // The compact search field lives in this scroll view. Replacing
          // its subtree on every keystroke would dismiss the mobile IME.
          key: wide ? ValueKey((_direction, _query.text)) : null,
          keyboardDismissBehavior: ScrollViewKeyboardDismissBehavior.onDrag,
          slivers: [
            if (!wide)
              SliverToBoxAdapter(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [controls, summary],
                ),
              ),
            if (rows.isEmpty)
              SliverFillRemaining(hasScrollBody: false, child: _empty(t))
            else
              SliverPadding(
                padding: wide
                    ? EdgeInsets.zero
                    : EdgeInsets.fromLTRB(
                        16,
                        0,
                        16,
                        16 + MediaQuery.viewInsetsOf(context).bottom,
                      ),
                sliver: SliverList.builder(
                  itemCount: rows.length,
                  itemBuilder: (context, i) => _HistoryLine(
                    key: ObjectKey(rows[i]),
                    row: rows[i],
                    wide: wide,
                    onDelete: () => _requestDelete(rows[i]),
                  ),
                ),
              ),
          ],
        );
        if (!wide) return list;
        return Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            controls,
            ColoredBox(
              color: t.cardBg,
              child: DefaultTextStyle.merge(
                style: TextStyle(
                  fontSize: 12,
                  fontWeight: FontWeight.w500,
                  color: t.textSecondary,
                ),
                child: const _Columns(
                  device: Text('设备'),
                  time: Text('开始时间'),
                  direction: Text('方向'),
                  type: Text('类型'),
                  duration: Text('时长'),
                  status: Text('状态'),
                ),
              ),
            ),
            Expanded(child: list),
            ColoredBox(color: t.cardBg, child: summary),
          ],
        );
      },
    );
    // Native desktop windows already own the title and caption controls.
    if (widget.standalone) {
      return ColoredBox(color: t.workspaceBg, child: body);
    }
    if (_mobile) {
      return MobileSecondaryPageScaffold(
        title: '连接记录',
        actions: [clearButton],
        scrollable: false,
        child: body,
      );
    }
    return ColoredBox(
      color: t.workspaceBg,
      child: SafeArea(
        child: Column(
          children: [
            Padding(
              padding: const EdgeInsets.fromLTRB(20, 12, 14, 4),
              child: Row(
                children: [
                  Expanded(
                    child: Text(
                      '连接记录',
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(
                        fontSize: 22,
                        fontWeight: FontWeight.w600,
                        color: t.textPrimary,
                      ),
                    ),
                  ),
                  clearButton,
                  const SizedBox(width: 8),
                  _iconButton(LucideIcons.x, '关闭', widget.onClose),
                ],
              ),
            ),
            Expanded(child: body),
          ],
        ),
      ),
    );
  }

  Widget _search(FarlinkTokens t) {
    const hint = '搜索设备名称或 ID';
    final icon = Icon(LucideIcons.search, size: 16, color: t.textSecondary);
    final clear = _query.text.isEmpty
        ? null
        : _iconButton(LucideIcons.x, '清除搜索', _query.clear, size: 28);
    if (_windows) {
      return fluent.TextBox(
        controller: _query,
        placeholder: hint,
        prefix: Padding(padding: const EdgeInsets.only(left: 10), child: icon),
        suffix: clear,
        autocorrect: false,
        enableSuggestions: false,
      );
    }
    return ShadInput(
      controller: _query,
      placeholder: const Text(hint),
      leading: icon,
      trailing: clear,
      autocorrect: false,
      enableSuggestions: false,
      textInputAction: TextInputAction.search,
    );
  }

  Widget _filters(FarlinkTokens t) {
    Widget choice(int n) {
      final selected = n == _direction;
      void select() => setState(() => _direction = n);
      final text = Text(_directions[n], maxLines: 1);
      if (_windows) {
        return fluent.ToggleButton(
          checked: selected,
          onChanged: (_) => select(),
          child: text,
        );
      }
      return Semantics(
        selected: selected,
        child: ShadButton.ghost(
          onPressed: select,
          padding: EdgeInsets.zero,
          height: _mobile ? 38 : 32,
          backgroundColor: selected ? t.workspaceBg : null,
          foregroundColor: selected ? t.brandBlue : t.textSecondary,
          child: text,
        ),
      );
    }

    return Container(
      padding: _windows ? null : const EdgeInsets.all(3),
      decoration: _windows
          ? null
          : BoxDecoration(
              color: t.softButtonBg,
              borderRadius: BorderRadius.circular(10),
            ),
      child: Row(
        spacing: 4,
        children: [
          for (var i = 0; i < _directions.length; i++)
            Expanded(child: choice(i)),
        ],
      ),
    );
  }

  Widget _empty(FarlinkTokens t) {
    if (widget.store.loading) {
      return Center(
        child: _windows
            ? const fluent.ProgressRing()
            : const HomeSpinner(size: 24),
      );
    }
    void reset() {
      _query.clear();
      setState(() => _direction = 0);
    }

    return Center(
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Icon(
              _filtered ? LucideIcons.search : LucideIcons.history,
              size: 34,
              color: t.textMuted,
            ),
            const SizedBox(height: 14),
            Text(
              _filtered ? '没有匹配的连接' : '暂无连接记录',
              style: TextStyle(
                color: t.textPrimary,
                fontWeight: FontWeight.w600,
                fontSize: 16,
              ),
            ),
            const SizedBox(height: 8),
            if (_filtered)
              _windows
                  ? fluent.Button(onPressed: reset, child: const Text('重置筛选'))
                  : ShadButton.link(onPressed: reset, child: const Text('重置筛选'))
            else
              Text(
                '连接成功后，设备和连接时长会显示在这里。',
                textAlign: TextAlign.center,
                style: TextStyle(fontSize: 13, color: t.textSecondary),
              ),
          ],
        ),
      ),
    );
  }

  Widget _confirmation(BuildContext context) {
    final t = FarlinkTokens.of(context);
    final row = _deleting;
    final title = Text(row == null ? '清空连接记录？' : '删除这条记录？');
    final detail = Text(
      row == null
          ? '将删除当前账号在此服务下所有已结束的本地记录。在线连接会保留，此操作无法撤销。'
          : '将删除与「${row.name}」在 ${_time(row.start)} 建立的连接记录，此操作无法撤销。',
    );
    final action = Text(row == null ? '确认清空' : '确认删除');
    const cancel = Text('取消');
    if (_windows) {
      return fluent.ContentDialog(
        title: title,
        content: detail,
        actions: [
          fluent.Button(onPressed: _cancel, child: cancel),
          fluent.FilledButton(onPressed: _delete, child: action),
        ],
      );
    }
    return Center(
      child: SingleChildScrollView(
        padding: const EdgeInsets.all(20),
        child: Container(
          constraints: const BoxConstraints(maxWidth: 380),
          padding: const EdgeInsets.all(22),
          decoration: BoxDecoration(
            color: t.workspaceBg,
            borderRadius: BorderRadius.circular(14),
          ),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              DefaultTextStyle.merge(
                style: TextStyle(
                  fontWeight: FontWeight.w600,
                  color: t.textPrimary,
                  fontSize: 17,
                ),
                child: title,
              ),
              const SizedBox(height: 10),
              DefaultTextStyle.merge(
                style: TextStyle(
                  color: t.textSecondary,
                  fontSize: 14,
                  height: 1.5,
                ),
                child: detail,
              ),
              const SizedBox(height: 20),
              Align(
                alignment: Alignment.centerRight,
                child: Wrap(
                  spacing: 10,
                  runSpacing: 6,
                  children: [
                    ShadButton.outline(onPressed: _cancel, child: cancel),
                    ShadButton.destructive(onPressed: _delete, child: action),
                  ],
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

Widget _iconButton(
  IconData icon,
  String label,
  VoidCallback onTap, {
  double? size,
}) {
  final image = Icon(icon, semanticLabel: label, size: 16);
  if (_windows) return fluent.IconButton(onPressed: onTap, icon: image);
  final extent = size ?? (_mobile ? 44.0 : 32.0);
  return ShadIconButton.ghost(
    icon: image,
    onPressed: onTap,
    width: extent,
    height: extent,
    padding: EdgeInsets.zero,
  );
}

class _Columns extends StatelessWidget {
  const _Columns({
    required this.device,
    required this.time,
    required this.direction,
    required this.type,
    required this.duration,
    required this.status,
    this.action,
  });
  final Widget device, time, direction, type, duration, status;
  final Widget? action;

  @override
  Widget build(BuildContext context) {
    final scale = (MediaQuery.textScalerOf(context).scale(14) / 14).clamp(
      1.0,
      2.0,
    );
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 24, vertical: 10),
      child: Row(
        spacing: 10,
        children: [
          Expanded(child: device),
          SizedBox(width: 148 * scale, child: time),
          SizedBox(width: 62 * scale, child: direction),
          SizedBox(width: 74 * scale, child: type),
          SizedBox(width: 79 * scale, child: duration),
          SizedBox(width: 64 * scale, child: status),
          SizedBox(width: 34, child: action),
        ],
      ),
    );
  }
}

class _HistoryLine extends StatelessWidget {
  const _HistoryLine({
    super.key,
    required this.row,
    required this.wide,
    required this.onDelete,
  });

  final ConnectionHistoryEntry row;
  final bool wide;
  final VoidCallback onDelete;

  @override
  Widget build(BuildContext context) {
    final t = FarlinkTokens.of(context);
    final end = row.end;
    final color = row.incoming ? t.textSecondary : t.brandBlue;
    final icon = switch (row.kind) {
      'files' => LucideIcons.folder,
      'watch' => LucideIcons.eye,
      'display' => LucideIcons.monitorSmartphone,
      'tool' => LucideIcons.wrench,
      _ => LucideIcons.monitor,
    };
    final number = TextStyle(
      fontSize: 12,
      color: t.textSecondary,
      fontFeatures: _digits,
    );
    final device = Row(
      children: [
        Container(
          width: wide ? 34 : 38,
          height: wide ? 34 : 38,
          decoration: BoxDecoration(
            color: t.brandBlue.withValues(alpha: .1),
            borderRadius: BorderRadius.circular(_windows ? 4 : 9),
          ),
          child: Icon(icon, color: t.brandBlue, size: 18),
        ),
        const SizedBox(width: 10),
        Expanded(
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(
                row.name,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                  fontWeight: FontWeight.w600,
                  fontSize: wide ? 13 : 15,
                ),
              ),
              const SizedBox(height: 3),
              Text(
                row.id.isEmpty ? '无设备 ID' : row.id,
                style: number,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
              ),
            ],
          ),
        ),
      ],
    );
    final status = Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Container(
          width: 7,
          height: 7,
          decoration: BoxDecoration(
            shape: BoxShape.circle,
            color: end == null ? t.onlineGreen : t.textMuted,
          ),
        ),
        const SizedBox(width: 6),
        Text(
          end == null ? '在线' : '已结束',
          style: TextStyle(
            fontSize: 12,
            color: end == null ? t.textPrimary : t.textSecondary,
          ),
        ),
      ],
    );
    final direction = Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Icon(
          row.incoming ? LucideIcons.arrowDownLeft : LucideIcons.arrowUpRight,
          color: color,
          size: 14,
        ),
        const SizedBox(width: 4),
        Text(_directions[row.incoming ? 2 : 1]),
      ],
    );
    final elapsed = Duration(
      milliseconds: (end ?? DateTime.now().millisecondsSinceEpoch) - row.start,
    );
    final duration = end == null
        ? SessionElapsed(
            elapsed.isNegative ? 0 : elapsed.inSeconds,
            style: number.copyWith(color: t.textPrimary),
          )
        : Text(
            '${_two(elapsed.inHours)}:${_two(elapsed.inMinutes % 60)}:${_two(elapsed.inSeconds % 60)}',
            style: number.copyWith(color: t.textPrimary),
          );
    final delete = end == null
        ? null
        : _iconButton(LucideIcons.trash2, '删除记录', onDelete);
    final time = Text(_time(row.start), style: number);
    final content = wide
        ? _Columns(
            device: device,
            time: time,
            direction: direction,
            type: Text(row.typeLabel),
            duration: duration,
            status: end == null
                ? status
                : ShadTooltip(
                    builder: (_) => Text('结束时间  ${_time(end)}'),
                    child: status,
                  ),
            action: delete,
          )
        : Container(
            margin: const EdgeInsets.only(bottom: 10),
            padding: const EdgeInsets.fromLTRB(14, 12, 12, 12),
            decoration: BoxDecoration(
              color:
                  _mobile &&
                      ShadTheme.of(context).brightness == Brightness.light
                  ? t.workspaceBg
                  : t.cardBg,
              borderRadius: BorderRadius.circular(_windows ? 4 : 10),
            ),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Row(
                  children: [
                    Expanded(child: device),
                    const SizedBox(width: 4),
                    status,
                    ?delete,
                  ],
                ),
                const SizedBox(height: 12),
                Wrap(
                  spacing: 12,
                  runSpacing: 4,
                  crossAxisAlignment: WrapCrossAlignment.center,
                  children: [direction, Text(row.typeLabel), duration],
                ),
                const SizedBox(height: 6),
                Wrap(
                  spacing: 4,
                  runSpacing: 4,
                  children: [
                    time,
                    if (end != null)
                      Text(
                        '– ${_time(end, relativeTo: row.start)}',
                        style: number,
                      ),
                  ],
                ),
              ],
            ),
          );
    return DefaultTextStyle.merge(
      style: TextStyle(fontSize: 13, color: t.textPrimary),
      child: wide
          ? DecoratedBox(
              decoration: BoxDecoration(
                border: Border(bottom: BorderSide(color: t.separator)),
              ),
              child: content,
            )
          : content,
    );
  }
}

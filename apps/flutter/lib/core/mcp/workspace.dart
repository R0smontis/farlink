// SPDX-License-Identifier: GPL-3.0-only
import 'dart:async';
import 'dart:io';

import 'jobs.dart';

typedef WorkspaceJson = Map<String, dynamic>;
typedef WorkspaceBackend = WorkspaceJson? Function(WorkspaceJson command);
typedef WorkspaceReview = Future<bool> Function(String title, String details);

class WorkspaceError implements Exception {
  const WorkspaceError(this.code);
  final String code;
}

const workspaceTools = {
  'farlink_inspect',
  'farlink_element',
  'farlink_launch',
  'farlink_files',
  'farlink_exec',
  'farlink_job',
};
Never _invalid() => throw const FormatException('invalid_arguments');
final _controls = RegExp(r'[\p{Cc}\p{Cf}\p{Zl}\p{Zp}]', unicode: true);
final _id = RegExp(r'^[A-Za-z0-9_-]{8,64}$');
String _text(Object? value, {int max = 1000, bool empty = false}) {
  if (value is! String ||
      (!empty && value.trim().isEmpty) ||
      value.runes.length > max ||
      _controls.hasMatch(value)) {
    _invalid();
  }
  return value;
}

int _number(Object? value, int min, int max) {
  if (value is! int || value < min || value > max) _invalid();
  return value;
}

void _fields(WorkspaceJson a, List<String> keys) {
  if (a.keys.any((k) => !keys.contains(k))) _invalid();
}

class AgentWorkspace {
  AgentWorkspace({
    required this.backend,
    required this.confirm,
    required this.files,
    required this.alias,
    SshStart? start,
  }) : jobs = AgentJobs(start: start);
  final WorkspaceBackend backend;
  final WorkspaceReview confirm;
  final bool files;
  final String alias;
  final AgentJobs jobs;
  String? _snapshot;
  String? _hostSnapshot;
  DateTime? _expires;
  final _elements = <int>{};
  final _apps = <String, ({String name, String path})>{};
  int? _pending;
  int _epoch = 0;

  void invalidateViews() {
    _snapshot = null;
    _hostSnapshot = null;
    _expires = null;
    _elements.clear();
    _apps.clear();
  }

  void interrupt() {
    ++_epoch;
    invalidateViews();
    jobs.clear();
    _discardPending();
  }

  void _discardPending() {
    final id = _pending;
    if (id == null) return;
    _pending = null;
    try {
      backend({'op': 'agent_discard', 'request_id': id});
    } catch (_) {
      // The native session may have already been destroyed.
    }
  }

  WorkspaceJson _request(WorkspaceJson c) {
    final reply = backend(c);
    if (reply == null) throw const WorkspaceError('core_unavailable');
    if (reply['ok'] != true) {
      final error = reply['error'];
      throw WorkspaceError(
        error is String &&
                RegExp(r'^[a-zA-Z][a-zA-Z0-9_.-]{0,63}$').hasMatch(error)
            ? error
            : 'remote_error',
      );
    }
    return reply;
  }

  Future<WorkspaceJson> _wait(
    int id,
    void Function() check, {
    int? offset,
    int? limit,
  }) async {
    final clock = Stopwatch()..start();
    final browser = offset != null;
    _pending = id;
    try {
      while (clock.elapsed < const Duration(seconds: 11)) {
        await Future<void>.delayed(const Duration(milliseconds: 35));
        check();
        final reply = _request({
          'op': browser ? 'agent_files' : 'agent_result',
          'request_id': id,
          if (browser) ...{
            'action': 'result',
            'offset': offset,
            'limit': limit,
          },
        });
        if (reply['pending'] == true) continue;
        if (!browser && reply['request_id'] != id) {
          throw const WorkspaceError('invalid_response');
        }
        _pending = null;
        return reply;
      }
      throw const WorkspaceError('outcome_unknown');
    } finally {
      if (_pending == id) _discardPending();
    }
  }

  Future<WorkspaceJson> _desktop(WorkspaceJson args, void Function() check) {
    check();
    final reply = _request({'op': 'agent_automation', 'arguments': args});
    final id = reply['request_id'];
    if (id is! int || id <= 0) throw const WorkspaceError('invalid_response');
    return _wait(id, check);
  }

  WorkspaceJson _element(WorkspaceJson args) {
    final index = _number(args['element_id'], 0, 127);
    if (_snapshot == null ||
        _snapshot != args['snapshot_id'] ||
        !_elements.contains(index) ||
        !DateTime.now().isBefore(_expires!)) {
      throw const WorkspaceError('stale_snapshot');
    }
    return {'snapshot_id': _hostSnapshot, 'element_id': index};
  }

  Future<WorkspaceJson> _inspect(
    WorkspaceJson args,
    void Function() check,
  ) async {
    final kind = args['kind'];
    if (kind == 'apps') {
      _fields(args, ['kind', 'offset', 'limit']);
      final reply = await _desktop({
        'operation': 'list_installed_apps',
        'offset': _number(args['offset'] ?? 0, 0, 2000),
        'limit': _number(args['limit'] ?? 50, 1, 100),
      }, check);
      check();
      _apps.clear();
      if (reply['apps'] is! List) {
        throw const WorkspaceError('invalid_response');
      }
      final apps = <WorkspaceJson>[];
      for (final row in (reply['apps'] as List).take(100)) {
        if (row is! WorkspaceJson ||
            row['name'] is! String ||
            row['path'] is! String) {
          continue;
        }
        final name = row['name'] as String, path = row['path'] as String;
        if (name.isEmpty ||
            path.isEmpty ||
            path.length > 4096 ||
            _controls.hasMatch(name) ||
            _controls.hasMatch(path)) {
          continue;
        }
        final token = agentToken();
        _apps[token] = (name: name, path: path);
        apps.add({'name': name, 'app_id': token});
      }
      return {
        'apps': apps,
        'total': reply['total'],
        if (reply['truncated'] == true) 'next_offset': reply['next_offset'],
      };
    }
    if (kind != 'windows' && kind != 'tree') _invalid();
    _fields(args, [
      'kind',
      if (kind == 'tree') ...[
        'max_nodes',
        'max_depth',
        'snapshot_id',
        'element_id',
      ],
    ]);
    if (args.containsKey('snapshot_id') != args.containsKey('element_id')) {
      _invalid();
    }
    final reply = await _desktop({
      'operation': kind,
      if (kind == 'tree') ...{
        'max_nodes': _number(args['max_nodes'] ?? 64, 1, 128),
        'max_depth': _number(args['max_depth'] ?? 8, 0, 16),
        if (args.containsKey('snapshot_id')) ..._element(args),
      },
    }, check);
    check();
    final host = reply['snapshot_id'], rows = reply['elements'];
    if (host is! String ||
        !RegExp(r'^ui_[0-9]{1,20}$').hasMatch(host) ||
        rows is! List) {
      throw const WorkspaceError('invalid_response');
    }
    _hostSnapshot = host;
    _snapshot = agentToken();
    _expires = DateTime.now().add(const Duration(seconds: 30));
    _elements.clear();
    final elements = <WorkspaceJson>[];
    for (final row in rows.take(128)) {
      if (row is! WorkspaceJson) continue;
      final id = row['element_id'];
      if (id is! int || id < 0 || id > 127) continue;
      if (row['secure'] == true) {
        elements.add({'element_id': id, 'secure': true, 'role': 'protected'});
      } else {
        _elements.add(id);
        elements.add({
          for (final key in [
            'element_id',
            'parent',
            'role',
            'name',
            'value',
            'bounds',
            'enabled',
            'focused',
            'pid',
            'app',
          ])
            if (row.containsKey(key)) key: row[key],
        });
      }
    }
    return {
      'snapshot_id': _snapshot,
      'expires_in_ms': 30000,
      'elements': elements,
      'truncated': reply['truncated'] == true,
      'coordinate_space': 'desktop_native',
    };
  }

  Future<WorkspaceJson> run(
    String tool,
    WorkspaceJson a, {
    required bool Function() live,
    required void Function(String) reserve,
  }) async {
    final epoch = _epoch;
    void check() {
      if (_epoch != epoch || !live()) {
        throw const WorkspaceError('access_revoked');
      }
    }

    void mutation() {
      final id = a['operation_id'];
      if (id is! String || !_id.hasMatch(id)) _invalid();
      reserve(id);
    }

    Future<void> review(String title, String detail) async {
      final ok = await confirm(
        title,
        detail,
      ).timeout(const Duration(seconds: 55), onTimeout: () => false);
      check();
      if (!ok) throw const WorkspaceError('operation_declined');
    }

    check();
    switch (tool) {
      case 'farlink_inspect':
        return _inspect(a, check);
      case 'farlink_element':
        final action = a['action'];
        if (!const {
          'press',
          'activate',
          'focus',
          'set_value',
        }.contains(action)) {
          _invalid();
        }
        _fields(a, [
          'action',
          'snapshot_id',
          'element_id',
          'operation_id',
          if (action == 'set_value') 'value',
        ]);
        final args = {
          'operation': action,
          ..._element(a),
          if (action == 'set_value') 'value': _text(a['value'], empty: true),
        };
        mutation();
        invalidateViews();
        await _desktop(args, check);
        return {'applied': true};
      case 'farlink_launch':
        _fields(a, ['app_id', 'operation_id']);
        final app = _apps[a['app_id']];
        if (app == null) throw const WorkspaceError('unknown_app');
        mutation();
        invalidateViews();
        await review('在被控端打开应用？', '${app.name}\n${app.path}');
        await _desktop({'operation': 'launch', 'application': app.path}, check);
        return {'launched': true};
      case 'farlink_files':
        if (!files) throw const WorkspaceError('files_not_granted');
        final action = a['action'];
        final request = <String, dynamic>{
          'op': 'agent_files',
          'action': action,
        };
        if (action == 'transfers') {
          _fields(a, ['action']);
          return {'tasks': _request(request)['tasks']};
        }
        final path = _text(
          a['path'] ?? (action == 'list' ? '@quick_access' : null),
          max: 1024,
        );
        request['path'] = path;
        if (action == 'list') {
          _fields(a, ['action', 'path', 'offset', 'limit']);
        } else if (action == 'mkdir') {
          _fields(a, ['action', 'operation_id', 'path', 'name']);
          final name = _text(a['name'], max: 255);
          if (name == '.' || name == '..' || name.contains(RegExp(r'[\\/]'))) {
            _invalid();
          }
          mutation();
          request['name'] = name;
          await review('在被控端新建文件夹？', '所在目录\n$path\n\n新文件夹\n$name');
        } else if (action == 'download' || action == 'upload') {
          _fields(a, ['action', 'operation_id', 'path', 'destination']);
          final dest = _text(a['destination'], max: 1024);
          final download = action == 'download';
          final local = download ? dest : path;
          if (!(Platform.isWindows
                  ? RegExp(r'^[A-Za-z]:[\\/]').hasMatch(local)
                  : local.startsWith('/')) ||
              local.split(RegExp(r'[\\/]')).any((p) => p == '..' || p == '.')) {
            _invalid();
          }
          mutation();
          await review(
            download ? '从被控端下载？' : '上传到被控端？',
            '${download ? '远端来源\n' : '本机来源\n'}$path${download ? '\n\n本机目标目录\n' : '\n\n远端目标目录\n'}$dest\n\n选择文件夹会传输其中的文件。已提交的传输需在文件窗口中取消。',
          );
          _request({...request, 'destination': dest});
          return {'submitted': true, 'completion': 'check_transfers'};
        } else {
          _invalid();
        }
        final offset = _number(a['offset'] ?? 0, 0, 1000000);
        final limit = _number(a['limit'] ?? 50, 1, 100);
        final id = _request(request)['id'];
        if (id is! int || id < 1) {
          throw const WorkspaceError('invalid_response');
        }
        return _wait(id, check, offset: offset, limit: limit);
      case 'farlink_exec':
        _fields(a, ['command', 'operation_id', 'timeout_ms', 'wait_ms']);
        if (alias.isEmpty) throw const WorkspaceError('ssh_not_granted');
        final command = _text(a['command']);
        final timeout = _number(a['timeout_ms'] ?? 60000, 1000, 300000);
        final wait = _number(a['wait_ms'] ?? 1000, 0, 10000);
        mutation();
        invalidateViews();
        await review(
          '使用 OpenSSH 执行命令？',
          '本机 SSH 配置「$alias」\n请核对目标主机。输出将返回给 AI，超时 ${timeout / 1000} 秒。\n\n$command',
        );
        return jobs.submit(alias, command, timeout, wait);
      case 'farlink_job':
        if (alias.isEmpty) throw const WorkspaceError('ssh_not_granted');
        final action = a['action'];
        if (action == 'list') {
          _fields(a, ['action']);
          return jobs.query('list', null, 0);
        }
        if (action != 'get' && action != 'cancel') _invalid();
        _fields(a, [
          'action',
          'job_id',
          if (action == 'get') 'wait_ms' else 'operation_id',
        ]);
        final id = _text(a['job_id'], max: 64);
        if (!_id.hasMatch(id)) _invalid();
        if (action == 'cancel') mutation();
        return jobs.query(action, id, _number(a['wait_ms'] ?? 0, 0, 10000));
      default:
        throw const WorkspaceError('unsupported');
    }
  }
}

// SPDX-License-Identifier: GPL-3.0-only
import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math';
import 'dart:typed_data';

typedef SshStart = Future<Process> Function(String binary, List<String> args);

String agentToken() =>
    base64Url.encode(List.generate(15, (_) => _rng.nextInt(256)));
final _rng = Random.secure();

/// The operator supplies a local OpenSSH config alias in the grant UI.
/// The requesting client cannot set an endpoint, key, port or SSH option.
bool validSshAlias(String value) =>
    RegExp(r'^[A-Za-z0-9][A-Za-z0-9._-]{0,62}$').hasMatch(value);

class _Output {
  final _bytes = BytesBuilder();
  bool truncated = false;
  void add(List<int> chunk) {
    final left = 32768 - _bytes.length;
    if (chunk.length > left) truncated = true;
    if (left > 0) {
      _bytes.add(chunk.length <= left ? chunk : chunk.sublist(0, left));
    }
  }

  String get text => utf8.decode(_bytes.toBytes(), allowMalformed: true);
}

class _Job {
  _Job(this.id);
  final String id;
  final started = DateTime.now().toUtc();
  final watch = Stopwatch()..start();
  final done = Completer<void>();
  final out = _Output(), err = _Output();
  Process? process;
  Timer? timer;
  String state = 'starting';
  int? exitCode;
  bool get running => !done.isCompleted;

  void finish(String status, [int? code]) {
    if (!running) return;
    timer?.cancel();
    watch.stop();
    state = status;
    exitCode = code;
    if (code == null) process?.kill(ProcessSignal.sigkill);
    done.complete();
  }

  Future<void> attach(Future<Process> pending) async {
    try {
      final p = await pending;
      process = p;
      unawaited(p.stdin.close().catchError((Object _) {}));
      if (!running) {
        p.kill(ProcessSignal.sigkill);
        await Future.wait([p.stdout.drain<void>(), p.stderr.drain<void>()]);
        return;
      }
      state = 'running';
      // Always drain both streams. Retaining only a prefix must never
      // cause a full pipe to hang the command.
      final (code, _, _) = await (
        p.exitCode,
        p.stdout.forEach((chunk) {
          if (running) out.add(chunk);
        }),
        p.stderr.forEach((chunk) {
          if (running) err.add(chunk);
        }),
      ).wait;
      finish(code == 255 ? 'ssh_error' : 'finished', code);
    } catch (_) {
      finish('ssh_unavailable');
    }
  }

  Future<Map<String, dynamic>> read(int waitMs) async {
    if (running && waitMs > 0) {
      await done.future.timeout(
        Duration(milliseconds: waitMs),
        onTimeout: () {},
      );
    }
    return describe(output: true);
  }

  Map<String, dynamic> describe({bool output = false}) => {
    'job_id': id,
    'state': state,
    'started': started.toIso8601String(),
    'elapsed_ms': watch.elapsedMilliseconds,
    'exit_code': exitCode,
    if (output) ...{
      'stdout': out.text,
      'stderr': err.text,
      'stdout_truncated': out.truncated,
      'stderr_truncated': err.truncated,
    },
    if (state == 'cancelled' || state == 'timeout')
      'remote_exit_unconfirmed': true,
  };
}

/// Jobs and their output are private to one live pairing, in memory only.
class AgentJobs {
  AgentJobs({SshStart? start}) : _start = start ?? _open;
  final SshStart _start;
  final _jobs = <String, _Job>{};
  static Future<Process> _open(String binary, List<String> args) =>
      Process.start(
        binary,
        args,
        runInShell: false,
        environment: const {'SSH_ASKPASS_REQUIRE': 'never'},
      );

  int get running => _jobs.values.where((j) => j.running).length;
  void clear() {
    for (final job in _jobs.values) {
      job.finish('cancelled');
    }
    _jobs.clear();
  }

  Future<Map<String, dynamic>> submit(
    String alias,
    String command,
    int timeoutMs,
    int waitMs,
  ) {
    if (!validSshAlias(alias)) throw StateError('ssh_not_granted');
    if (running >= 2) throw StateError('job_limit');
    if (_jobs.length >= 16) {
      _jobs.remove(_jobs.values.firstWhere((j) => !j.running).id);
    }
    final job = _Job(agentToken());
    _jobs[job.id] = job;
    job.timer = Timer(
      Duration(milliseconds: timeoutMs),
      () => job.finish('timeout'),
    );
    final binary = Platform.isWindows
        ? '${Platform.environment['SystemRoot'] ?? r'C:\Windows'}\\System32\\OpenSSH\\ssh.exe'
        : '/usr/bin/ssh';
    final args = [
      '-n',
      '-T',
      '-a',
      '-x',
      for (final setting in const [
        'BatchMode=yes',
        'StrictHostKeyChecking=yes',
        'UpdateHostKeys=no',
        'PasswordAuthentication=no',
        'KbdInteractiveAuthentication=no',
        'ClearAllForwardings=yes',
        'PermitLocalCommand=no',
        'RemoteCommand=none',
        'ControlMaster=no',
        'ControlPath=none',
        'ConnectTimeout=8',
        'ConnectionAttempts=1',
      ]) ...['-o', setting],
      '--',
      alias,
      command,
    ];
    unawaited(job.attach(Future.sync(() => _start(binary, args))));
    return job.read(waitMs);
  }

  Future<Map<String, dynamic>> query(
    String action,
    String? id,
    int waitMs,
  ) async {
    if (action == 'list') {
      return {
        'jobs': [for (final j in _jobs.values) j.describe()],
      };
    }
    final job = _jobs[id];
    if (job == null) throw StateError('unknown_job');
    if (action == 'cancel') job.finish('cancelled');
    return job.read(waitMs);
  }
}

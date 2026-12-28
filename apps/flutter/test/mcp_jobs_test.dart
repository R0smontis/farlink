// SPDX-License-Identifier: GPL-3.0-only
import 'dart:async';
import 'dart:io';

import 'package:farlink_app/core/mcp/jobs.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  test('rejects options, user names, spaces and paths as host aliases', () {
    for (final bad in [
      '',
      '-F',
      'ssh host',
      'user@host',
      'x/y',
      'host:22',
      'a\nb',
    ]) {
      expect(validSshAlias(bad), isFalse);
    }
    expect(validSshAlias('build-01.internal'), isTrue);
  });

  test(
    'system OpenSSH accepts the job options without a user profile',
    () async {
      // -G prints the effective config without connecting. Do not read any
      // user's ssh_config or use an actual hostname in this regression test.
      final jobs = AgentJobs(
        start: (binary, args) =>
            Process.start(binary, ['-G', '-F', '/dev/null', ...args]),
      );
      addTearDown(jobs.clear);
      final result = await jobs.submit('example.invalid', 'status', 5000, 5000);
      expect(result['exit_code'], 0);
      final settings = <String, String>{};
      for (final line in (result['stdout'] as String).split('\n')) {
        final split = line.indexOf(' ');
        if (split > 0) {
          settings[line.substring(0, split)] = line.substring(split + 1);
        }
      }
      for (final name in [
        'batchmode',
        'stricthostkeychecking',
        'clearallforwardings',
      ]) {
        expect(settings[name], anyOf('yes', 'true'), reason: name);
      }
      for (final name in [
        'forwardagent',
        'forwardx11',
        'passwordauthentication',
        'kbdinteractiveauthentication',
        'permitlocalcommand',
        'controlmaster',
        'updatehostkeys',
      ]) {
        expect(settings[name], anyOf('no', 'false'), reason: name);
      }
    },
    skip: Platform.isWindows || !File('/usr/bin/ssh').existsSync(),
  );

  final available =
      Process.runSync(Platform.isWindows ? 'where' : 'which', [
        'node',
      ]).exitCode ==
      0;

  // Spawn local test processes only. Input is never interpolated into a script.
  group('workspace job lifecycle', () {
    test('drains oversized stdout and stderr without blocking', () async {
      final jobs = AgentJobs(
        start: (_, args) => Process.start('node', [
          '-e',
          "process.stdout.write('x'.repeat(262144));process.stderr.write('y'.repeat(262144));process.exitCode=255;",
        ]),
      );
      addTearDown(jobs.clear);
      final result = await jobs.submit('unit', 'test', 10000, 10000);
      expect(result['exit_code'], 255);
      expect(result['state'], 'ssh_error');
      for (final key in ['stdout', 'stderr']) {
        expect(result[key], hasLength(32768));
        expect(result['${key}_truncated'], true);
      }
      final list = await jobs.query('list', null, 0);
      expect((list['jobs'] as List).single, isNot(contains('stdout')));
    });

    test('enforces concurrency, cancel, timeout and revoke', () async {
      final jobs = AgentJobs(
        start: (_, args) =>
            Process.start('node', ['-e', 'setInterval(()=>{},1000)']),
      );
      addTearDown(jobs.clear);
      final a = await jobs.submit('unit', 'test', 10000, 0);
      final b = await jobs.submit('unit', 'test', 450, 0);
      expect(jobs.running, 2);
      expect(() => jobs.submit('unit', 'test', 10000, 0), throwsStateError);
      final cancelled = await jobs.query('cancel', a['job_id'] as String, 0);
      expect(cancelled['state'], 'cancelled');
      expect(cancelled['remote_exit_unconfirmed'], true);
      final expired = await jobs.query('get', b['job_id'] as String, 3000);
      expect(expired['state'], 'timeout');
      expect(expired['remote_exit_unconfirmed'], true);
      await jobs.submit('unit', 'test', 10000, 0);
      jobs.clear();
      expect(jobs.running, 0);
      expect((await jobs.query('list', null, 0))['jobs'], isEmpty);
    });

    test('late process start after cancellation closes immediately', () async {
      final gate = Completer<Process>();
      final jobs = AgentJobs(start: (_, args) => gate.future);
      final running = jobs.submit('unit', 'test', 10000, 10000);
      jobs.clear();
      final proc = await Process.start('node', [
        '-e',
        'setInterval(()=>{},1000)',
      ]);
      addTearDown(() {
        proc.kill();
      });
      gate.complete(proc);
      expect((await running)['state'], 'cancelled');
      await proc.exitCode.timeout(const Duration(seconds: 3));
    });
  }, skip: available ? false : 'Requires Node.js to simulate child processes');
}

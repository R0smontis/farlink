import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

/// The launcher lives in the signed application bundle (macOS) or alongside
/// the installed runtime (Windows). Never look in the current working directory.
class McpDesktopSetup {
  const McpDesktopSetup({required this.windows, required this.script});

  final bool windows;
  final String script;

  static bool get supported =>
      defaultTargetPlatform == TargetPlatform.macOS ||
      defaultTargetPlatform == TargetPlatform.windows;

  factory McpDesktopSetup.forExecutable(
    String executable, {
    required bool windows,
  }) {
    final path = Uri.file(executable, windows: windows)
        .resolve(
          windows ? 'data/mcp/server.mjs' : '../Resources/mcp/server.mjs',
        )
        .toFilePath(windows: windows);
    return McpDesktopSetup(windows: windows, script: path);
  }

  String get shell => windows ? ' PowerShell ' : '终端';

  String get command {
    // Quote for the specific shell shown in the guide, including an apostrophe
    // in a portable folder name. JSON clients get a raw argv entry instead.
    final quoted = script.replaceAll("'", windows ? "''" : r"'\''");
    return "codex mcp add farlink -- node '$quoted'";
  }

  String get json => const JsonEncoder.withIndent('  ').convert({
    'mcpServers': {
      'farlink': {
        'command': 'node',
        'args': [script],
      },
    },
  });
}

final mcpSetupProvider = Provider.autoDispose<McpDesktopSetup?>((ref) {
  if (!Platform.isMacOS && !Platform.isWindows) return null;
  final setup = McpDesktopSetup.forExecutable(
    Platform.resolvedExecutable,
    windows: Platform.isWindows,
  );
  if (setup.script.contains(RegExp(r'[\r\n]')) ||
      !File(setup.script).existsSync()) {
    return null;
  }
  return setup;
});

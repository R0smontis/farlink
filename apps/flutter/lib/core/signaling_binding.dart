/// The shareable subset of MiniRTC signaling addresses. Manual settings can
/// still accept deployment-specific addresses outside this format.
class SignalingBinding {
  const SignalingBinding._(this.host, this.port, this.path);

  final String host; // Includes brackets for an IPv6 literal.
  final int port;
  final String path;

  String get serverHost => '$host$path';
  String get displayUrl => 'wss://$host:$port$path';

  static final _url = RegExp(
    r'^wss://(\[[a-fA-F0-9:.]+\]|[a-zA-Z0-9.-]+)(?::([0-9]{1,5}))?(/[a-zA-Z0-9._~/-]*)?$',
  );
  static final _numericHost = RegExp(r'^[0-9.]+$');

  static SignalingBinding? tryParse(String input) {
    // Cap input before any normalization. Never silently truncate a link.
    if (input.length > 512) return null;
    final text = input.trim();
    final match = _url.firstMatch(text);
    if (match == null || match.end != text.length) return null;
    final host = match.group(1)!.toLowerCase();
    if (host.startsWith('[')) {
      try {
        Uri.parseIPv6Address(host.substring(1, host.length - 1));
      } on FormatException {
        return null;
      }
    } else {
      final labels = host.split('.');
      if (host.length > 253 ||
          labels.any(
            (label) =>
                label.isEmpty ||
                label.length > 63 ||
                label.startsWith('-') ||
                label.endsWith('-'),
          )) {
        return null;
      }
      if (_numericHost.hasMatch(host)) {
        try {
          Uri.parseIPv4Address(
            host,
          ); // Four canonical decimal octets, never octal.
        } on FormatException {
          return null;
        }
      }
    }
    final port = int.parse(match.group(2) ?? '443');
    if (port < 1 || port > 65535) return null;
    var path = match.group(3) ?? '';
    if (path == '/') path = '';
    if (host.length + path.length > 255 ||
        path.contains('//') ||
        path.split('/').any((part) => part == '.' || part == '..')) {
      return null;
    }
    return SignalingBinding._(host, port, path);
  }
}

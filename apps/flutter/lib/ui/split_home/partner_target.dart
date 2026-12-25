import 'dart:io';

/// A null port denotes a Farlink ID. An IPv6 literal with a custom port must
/// use brackets, so that the final group of a bare address is never lost.
typedef PartnerTarget = ({String address, int? port});

PartnerTarget parsePartnerTarget(String input) {
  final text = input.trim().replaceAll('：', ':');
  const invalid = FormatException('请输入正确的设备 ID 或 IP 地址');
  if (text.isEmpty) throw invalid;
  if (!text.contains(RegExp(r'[:.\[\]]')) &&
      text.toLowerCase() != 'localhost') {
    final id = text.replaceAll(RegExp(r'\s+'), '');
    if (!RegExp(r'^[a-zA-Z0-9_-]+$').hasMatch(id)) throw invalid;
    return (address: id, port: null);
  }

  var host = text;
  String? rawPort;
  if (text.startsWith('[')) {
    final match = RegExp(r'^\[([^\]]+)\](?::(.*))?$').firstMatch(text);
    if (match == null) throw invalid;
    host = match[1]!;
    if (InternetAddress.tryParse(host)?.type != InternetAddressType.IPv6) {
      throw invalid;
    }
    rawPort = match[2];
  } else if (':'.allMatches(text).length == 1) {
    final colon = text.indexOf(':');
    host = text.substring(0, colon).trim();
    rawPort = text.substring(colon + 1).trim();
  }
  if (InternetAddress.tryParse(host) == null) {
    final label = RegExp(r'^[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?$');
    if (host.length > 253 ||
        RegExp(r'^[\d.]+$').hasMatch(host) ||
        !host.split('.').every(label.hasMatch)) {
      throw invalid;
    }
  }
  final port = rawPort == null ? 52888 : int.tryParse(rawPort, radix: 10);
  if (port == null ||
      port < 1 ||
      port > 65535 ||
      (rawPort != null && !RegExp(r'^\d+$').hasMatch(rawPort))) {
    throw const FormatException('端口号应为 1 到 65535 之间的整数');
  }
  return (address: host, port: port);
}

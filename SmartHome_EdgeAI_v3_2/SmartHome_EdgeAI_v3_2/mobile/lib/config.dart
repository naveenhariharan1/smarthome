import 'package:flutter_secure_storage/flutter_secure_storage.dart';

class ConnectionConfig {
  final String cloud, lan, token;
  const ConnectionConfig(this.cloud, this.lan, this.token);
  static const storage = FlutterSecureStorage();
  static Future<ConnectionConfig> load() async => ConnectionConfig(
    await storage.read(key: 'cloud') ?? '',
    await storage.read(key: 'lan') ?? '',
    await storage.read(key: 'token') ?? '');
  static Uri endpoint(String base, String path, {bool socket = false}) {
    final uri = Uri.parse(base.trim());
    if (uri.scheme != 'https' || uri.host.isEmpty || uri.userInfo.isNotEmpty || uri.hasQuery || uri.hasFragment) {
      throw const FormatException('Use a trusted HTTPS base URL');
    }
    return uri.replace(scheme: socket ? 'wss' : 'https', path: '${uri.path.replaceFirst(RegExp(r'/+$'), '')}/$path');
  }
  Future<void> save() async {
    if (cloud.isEmpty && lan.isEmpty) throw const FormatException('Enter at least one endpoint');
    for (final base in [cloud,lan]) { if (base.isNotEmpty) endpoint(base,'state'); }
    if (token.length < 32) throw const FormatException('Token must have at least 32 characters');
    await storage.write(key:'cloud',value:cloud);
    await storage.write(key:'lan',value:lan);
    await storage.write(key:'token',value:token);
  }
}

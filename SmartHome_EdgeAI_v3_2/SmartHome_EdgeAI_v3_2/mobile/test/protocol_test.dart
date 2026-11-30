import 'package:flutter_test/flutter_test.dart';
import 'package:smarthome/ble.dart';
import 'package:smarthome/config.dart';
void main(){test('scan formats',(){expect(parseNetwork('1. Home, -55')?.ssid,'Home');expect(parseNetwork('Office (RSSI: -70 dBm)')?.rssi,-70);expect(parseNetwork('{"ssid":"Guest","rssi":-80}')?.ssid,'Guest');expect(parseNetwork('Connected! IP: 192.168.1.2'),isNull);});test('HTTPS endpoints and prefix',(){expect(ConnectionConfig.endpoint('https://home.example.com/smarthome/','ws/app',socket:true).toString(),'wss://home.example.com/smarthome/ws/app');expect(()=>ConnectionConfig.endpoint('http://192.168.0.1','state'),throwsFormatException);});}

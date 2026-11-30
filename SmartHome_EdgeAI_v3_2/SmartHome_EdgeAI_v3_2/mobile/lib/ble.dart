import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math';
import 'package:flutter/foundation.dart';
import 'package:flutter_secure_storage/flutter_secure_storage.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:permission_handler/permission_handler.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

final bleProvider=ChangeNotifierProvider<BleTerminal>((ref)=>BleTerminal());
final nus=Guid('6E400001-B5A3-F393-E0A9-E50E24DCCA9E');
final rxId=Guid('6E400002-B5A3-F393-E0A9-E50E24DCCA9E');
final txId=Guid('6E400003-B5A3-F393-E0A9-E50E24DCCA9E');
class LogLine {final DateTime time=DateTime.now(); final String direction,text;LogLine(this.direction,this.text);}
class Network {final String ssid;final int rssi;const Network(this.ssid,this.rssi);}
// Firmware's scan format is unspecified. Accept common line formats and JSON lines.
Network? parseNetwork(String line){
  try{final x=jsonDecode(line);if(x is Map && x['ssid'] is String && x['rssi'] is num)return Network(x['ssid'],(x['rssi'] as num).toInt());}catch(_){}
  final labeled=RegExp(r'^(?:\d+[.)]\s*)?(?:SSID:\s*)?(.+?)\s*[,|]\s*(?:RSSI:\s*)?(-\d+)(?:\s*dBm)?\s*$',caseSensitive:false).firstMatch(line);
  final bracket=RegExp(r'^(?:\d+[.)]\s*)?(.+?)\s+\((?:RSSI:\s*)?(-\d+)(?:\s*dBm)?\)\s*$',caseSensitive:false).firstMatch(line);
  final m=labeled??bracket;if(m==null)return null;return Network(m.group(1)!.trim(),int.parse(m.group(2)!));
}
class BleTerminal extends ChangeNotifier {
  final logs=<LogLine>[]; final networks=<String,Network>{}; List<ScanResult> devices=[];
  BluetoothDevice? device; BluetoothCharacteristic? _rx; StreamSubscription? _scan,_notify,_connection;
  int? rssi; String? connectedId; bool busy=false,connected=false,provisioning=false,_disposed=false,_sending=false; String? ip; String error='';
  bool _manualDisconnect=false,_autoBusy=false; DateTime? _lastAuto;
  final _buffer=<int>[]; Timer? _flush,_wifiTimeout; String? _secret;
  void _refresh(){if(!_disposed)notifyListeners();}
  void _log(String d,String text){if(_secret!=null && _secret!.isNotEmpty)text=text.replaceAll(_secret!,'[redacted]');
    text=text.replaceAll(RegExp(r'WIFI:[^\r\n]*',caseSensitive:false),'WIFI:[redacted]');logs.add(LogLine(d,text));if(logs.length>500)logs.removeAt(0);_refresh();}
  Future<void> scan() async {if(busy)return;busy=true;error='';devices=[];_refresh();
    try{if(Platform.isAndroid){final p=await [Permission.bluetoothScan,Permission.bluetoothConnect].request();
        if(p.values.any((x)=>x.isPermanentlyDenied))throw Exception('Enable Bluetooth permission in Settings');
        // Older Android versions use location permission for BLE scanning.
        if(p.values.any((x)=>x.isDenied)){await Permission.locationWhenInUse.request();}}
      if(await FlutterBluePlus.adapterState.first.timeout(const Duration(seconds:5))!=BluetoothAdapterState.on)throw Exception('Turn on Bluetooth');
      await _scan?.cancel();_scan=FlutterBluePlus.onScanResults.listen((list){devices=list.where((x)=>x.advertisementData.serviceUuids.contains(nus)||x.advertisementData.advName=='SmartHome'||x.device.platformName=='SmartHome').toList();_refresh();},onError:(Object e){error='BLE scan failed';_refresh();});
      await FlutterBluePlus.startScan(withServices:[nus],withNames:['SmartHome'],timeout:const Duration(seconds:8));
      await FlutterBluePlus.isScanning.where((x)=>!x).first.timeout(const Duration(seconds:12));
    }catch(e){error=e.toString();}finally{busy=false;_refresh();}}
  Future<void> connect(ScanResult result) async {if(busy)return;_manualDisconnect=false;busy=true;error='';_refresh();
    try{await disconnect(manual:false);await FlutterBluePlus.stopScan();device=result.device;rssi=result.rssi;await device!.connect(timeout:const Duration(seconds:12));
      _connection=device!.connectionState.listen((s){if(s==BluetoothConnectionState.disconnected){connected=false;_rx=null;provisioning=false;_wifiTimeout?.cancel();_refresh();}});
      final services=await device!.discoverServices();final service=services.firstWhere((s)=>s.uuid==nus);
      _rx=service.characteristics.firstWhere((c)=>c.uuid==rxId);final tx=service.characteristics.firstWhere((c)=>c.uuid==txId);
      _notify=tx.onValueReceived.listen(_receive);await tx.setNotifyValue(true);connected=true;connectedId=device!.remoteId.toString();await send('SCAN');unawaited(const FlutterSecureStorage().write(key:'preferredBleId',value:connectedId).catchError((Object _){}));
    }catch(e){error='BLE connection failed: $e';await disconnect(manual:false);}finally{busy=false;_refresh();}}
  void _receive(List<int> bytes){_flush?.cancel();for(final b in bytes){if(b==10){_line();}else if(b!=13){_buffer.add(b);if(_buffer.length>8192){_buffer.clear();_log('SYS','Oversized notification discarded');}}}
    // Some NUS firmware sends a line without newline; flush after idle.
    _flush=Timer(const Duration(milliseconds:350),_line);}
  void _line(){if(_buffer.isEmpty)return;final line=utf8.decode(_buffer,allowMalformed:true);_buffer.clear();_log('RX',line);
    final n=parseNetwork(line);if(n!=null){networks[n.ssid]=n;_refresh();}
    final m=RegExp(r'Connected!\s*IP:\s*((?:\d{1,3}\.){3}\d{1,3})',caseSensitive:false).firstMatch(line);
    if(m!=null){ip=m.group(1);unawaited(const FlutterSecureStorage().write(key:'lastEspIp',value:ip).catchError((Object _){ }));provisioning=false;_wifiTimeout?.cancel();_log('SYS','Wi-Fi provisioned. Configure the Python server URL separately.');}
    else if(provisioning && RegExp(r'failed|wrong password|connection error',caseSensitive:false).hasMatch(line)){provisioning=false;_wifiTimeout?.cancel();error='Wi-Fi connection failed';_refresh();}}
  Future<void> send(String command) async {if(command.contains(RegExp(r'[\r\n]')))throw const FormatException('Only one command at a time');final c=_rx;final d=device;if(!connected||c==null||d==null)throw StateError('Connect to SmartHome first');if(_sending)throw StateError('Another BLE write is in progress');
    _sending=true;try{if(command.toUpperCase().startsWith('WIFI:')){final split=command.indexOf(',');if(split>=0)_secret=command.substring(split+1);}
      if(command.trim().toUpperCase()=='SCAN'){networks.clear();_refresh();}final bytes=utf8.encode('$command\n');if(bytes.length>512)throw const FormatException('Command too long');
      final chunk=max(1,d.mtuNow-3);for(var i=0;i<bytes.length;i+=chunk){await c.write(bytes.sublist(i,min(i+chunk,bytes.length)),withoutResponse:!c.properties.write && c.properties.writeWithoutResponse);}
      _log('TX',command.startsWith('WIFI:')?'WIFI:[redacted]':command);
    }finally{_sending=false;}}
  Future<void> provision(String ssid,String password) async {if(provisioning)throw StateError('Provisioning already running');if(ssid.isEmpty||ssid.contains(RegExp(r'[,\r\n]'))||password.contains(RegExp(r'[,\r\n]')))throw const FormatException('SSID/password cannot contain comma or newline in this firmware protocol');
    _secret=password;ip=null;provisioning=true;error='';_refresh();try{await send('WIFI:$ssid,$password');if(provisioning)_wifiTimeout=Timer(const Duration(seconds:35),(){provisioning=false;error='No Wi-Fi confirmation received';_refresh();});}catch(_){provisioning=false;_refresh();rethrow;}}
  Future<void> disconnect({bool manual=true}) async {if(manual)_manualDisconnect=true;_flush?.cancel();_wifiTimeout?.cancel();await _notify?.cancel();await _connection?.cancel();try{await device?.disconnect();}catch(_){}device=null;rssi=null;_rx=null;connected=false;provisioning=false;_buffer.clear();_secret=null;_refresh();}
  Future<void> autoConnect({bool trustedOnly=false}) async {
    if(connected||busy)return;
    if(!trustedOnly)_manualDisconnect=false;
    final preferred=await const FlutterSecureStorage().read(key:'preferredBleId');
    if(trustedOnly&&(preferred==null||_manualDisconnect))return;
    await scan();
    if(connected||busy||_disposed||(trustedOnly&&_manualDisconnect))return;
    final matches=devices.where((d)=>d.advertisementData.advName=='SmartHome'||d.advertisementData.serviceUuids.contains(nus)).toList();
    final known=matches.where((d)=>d.device.remoteId.toString()==preferred).toList();
    if(known.length==1){await connect(known.first);}else if(!trustedOnly&&matches.length==1){await connect(matches.first);}
  }
  Future<void> reconnectTrusted() async {
    if(_disposed||_manualDisconnect||_autoBusy||connected||busy)return;
    if(_lastAuto!=null&&DateTime.now().difference(_lastAuto!)<const Duration(seconds:30))return;
    _autoBusy=true;_lastAuto=DateTime.now();
    try{await autoConnect(trustedOnly:true);}catch(_){ }finally{_autoBusy=false;}
  }
  Future<void> refreshRssi() async {if(!connected||device==null)return;try{rssi=await device!.readRssi();_refresh();}catch(_) {}}
  void clearLogs(){logs.clear();_refresh();}
  @override void dispose(){_disposed=true;_scan?.cancel();FlutterBluePlus.stopScan();unawaited(disconnect());super.dispose();}
}

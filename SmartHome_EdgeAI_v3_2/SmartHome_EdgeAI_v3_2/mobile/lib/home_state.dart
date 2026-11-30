import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:uuid/uuid.dart';
import 'config.dart';

final homeProvider = ChangeNotifierProvider<HomeState>((ref) => HomeState());
const deviceNames = {'device1':'Bedroom Light','device2':'Balcony Light','device3':'Kitchen Light','device4':'Bedroom Fan','device5':'Living Room Light'};
class Pending {
  final String id; final bool desired; final Timer timer;
  Pending(this.id,this.desired,this.timer);
}
class HomeState extends ChangeNotifier {
  ConnectionConfig config = const ConnectionConfig('','','');
  WebSocket? _socket; Timer? _ping, _retry; bool _disposed=false;
  int _generation=0; int _attempt=0; int _revision=-1; String? _epoch;
  bool online=false; String route='', base='', error=''; int? latency; bool _probingLan=false; DateTime? _lastLanProbe;
  Map<String,dynamic>? snapshot; final pending=<String,Pending>{};
  final _pings=<String,Stopwatch>{}; DateTime? _lastPong;
  HomeState(){unawaited(_load());}
  Future<void> _load() async {try{final c=await ConnectionConfig.load();if(!_disposed && _generation==0){config=c; reconnect();}}catch(e){if(!_disposed){error='Cannot load settings';notifyListeners();}}}
  Future<void> configure(ConnectionConfig next) async {await next.save(); if(_disposed)return;config=next;snapshot=null;reconnect();}
  bool? actual(String id) => snapshot?['actuators']?[id]?['state'] as bool?;
  bool? shown(String id) => pending[id]?.desired ?? actual(id);
  void reconnect(){if(_disposed)return;_generation++;_attempt=0;_disconnect();unawaited(_connect(_generation));}
  void _disconnect(){_retry?.cancel();_ping?.cancel();_socket?.close();_socket=null;online=false;latency=null;route='';base='';_pings.clear();_lastPong=null;_epoch=null;_revision=-1;
    if(pending.isNotEmpty)error='Connection lost; command outcome unknown';
    for(final p in pending.values){p.timer.cancel();}pending.clear();if(!_disposed)notifyListeners();}
  Future<void> _connect(int generation) async {
    if(_disposed || generation!=_generation || config.token.isEmpty)return;
    for(final entry in [('LAN',config.lan),('Cloud',config.cloud)]){
      if(entry.$2.isEmpty)continue; WebSocket? ws;
      try{
        final uri=ConnectionConfig.endpoint(entry.$2,'ws/app',socket:true);
        final opening=WebSocket.connect(uri.toString(),headers:{'Authorization':'Bearer ${config.token}'});
        try{ws=await opening.timeout(const Duration(seconds:4));}on TimeoutException{unawaited(opening.then<void>((lateSocket) async {await lateSocket.close();},onError:(Object _){}));rethrow;}
        if(_disposed || generation!=_generation){await ws!.close();return;}
        final current=ws!; final first=Completer<bool>(); Map<String,dynamic>? initial;
        final sub=current.listen((data){
          if(generation!=_generation || _disposed)return;
          try{final msg=jsonDecode(data as String) as Map<String,dynamic>;
            if(!first.isCompleted){if(msg['type']=='telemetry'){initial=msg;first.complete(msg['online']==true);}return;}
            if(identical(_socket,current)){_message(msg);}else if(msg['type']=='telemetry'){initial=msg;}
          }catch(_){if(!first.isCompleted)first.complete(false);}
        },onError:(Object e){if(!first.isCompleted)first.complete(false);if(identical(_socket,current))_lost(generation);},onDone:(){if(!first.isCompleted)first.complete(false);if(identical(_socket,current))_lost(generation);});
        final ready=await first.future.timeout(const Duration(seconds:4));
        if(!ready || _disposed || generation!=_generation){await sub.cancel();await current.close();continue;}
        _socket=current;route=entry.$1;base=entry.$2;error='';_attempt=0;_lastPong=DateTime.now();
        if(initial!=null)_message(initial!);
        if(!identical(_socket,current))return;
        _ping=Timer.periodic(const Duration(seconds:5),(_)=>_sendPing(generation));_sendPing(generation);notifyListeners();return;
      }catch(_){await ws?.close();if(generation!=_generation || _disposed)return;}
    }
    if(generation!=_generation || _disposed)return;error='Home hub unavailable. Retrying…';notifyListeners();_schedule(generation);
  }
  void _schedule(int generation){_retry?.cancel();final seconds=[1,2,4,8,16,30][_attempt.clamp(0,5).toInt()];_attempt++;_retry=Timer(Duration(seconds:seconds),()=>unawaited(_connect(generation)));}
  void _lost(int generation){if(generation!=_generation || _disposed)return;_generation++;_disconnect();_schedule(_generation);}
  void _message(Map<String,dynamic> msg){
    switch(msg['type']){
      case 'telemetry':
        final epoch=msg['epoch'] as String?;final rev=msg['revision'] as int? ?? 0;
        if(epoch==_epoch && rev<_revision)return;_epoch=epoch;_revision=rev;
        online=msg['online']==true; if(msg['snapshot'] is Map)snapshot=Map<String,dynamic>.from(msg['snapshot']);
        if(!online){_lost(_generation);return;} break;
      case 'pong':final sw=_pings.remove(msg['id']);if(sw!=null){latency=sw.elapsedMilliseconds;_lastPong=DateTime.now();}if(msg['online']!=true){_lost(_generation);return;}break;
      case 'command_result':
        String? key;for(final e in pending.entries){if(e.value.id==msg['command_id']){key=e.key;break;}}
        if(key!=null){pending.remove(key)?.timer.cancel();if(msg['ok']!=true)error=msg['error']?.toString()??'Command failed';else error='';}break;
    }notifyListeners();
  }
  Future<void> _probeLan(int generation) async {
    if(_probingLan || route!='Cloud' || config.lan.isEmpty || pending.isNotEmpty)return;
    if(_lastLanProbe!=null && DateTime.now().difference(_lastLanProbe!)<const Duration(seconds:30))return;
    _lastLanProbe=DateTime.now();_probingLan=true;
    final client=HttpClient()..connectionTimeout=const Duration(seconds:2);
    try {
      final req=await client.getUrl(ConnectionConfig.endpoint(config.lan,'state')).timeout(const Duration(seconds:3));
      req.followRedirects=false;req.headers.set('Authorization','Bearer ${config.token}');
      final res=await req.close().timeout(const Duration(seconds:3));
      if(res.statusCode!=200)return;
      final raw=await res.transform(utf8.decoder).join().timeout(const Duration(seconds:3));
      final data=jsonDecode(raw);
      if(!_disposed && generation==_generation && route=='Cloud' && pending.isEmpty && data is Map && data['online']==true)reconnect();
    }catch(_){}finally{client.close(force:true);_probingLan=false;}
  }
  void _sendPing(int generation){if(_socket==null)return;unawaited(_probeLan(generation));if(_lastPong!=null && DateTime.now().difference(_lastPong!)>const Duration(seconds:16)){_lost(generation);return;}
    final id=const Uuid().v4();_pings[id]=Stopwatch()..start();try{_socket!.add(jsonEncode({'type':'ping','id':id}));}catch(_){_lost(generation);}}
  void toggle(String id,bool value){if(!online || _socket==null || pending.containsKey(id))return;
    final cmd=const Uuid().v4();pending[id]=Pending(cmd,value,Timer(const Duration(seconds:14),(){pending.remove(id);error='Command timed out; outcome unknown';notifyListeners();}));error='';notifyListeners();
    try{_socket!.add(jsonEncode({'type':'command','command':{'command_id':cmd,'target_device':id,'action':value?'turn_on':'turn_off'}}));}catch(_){_lost(_generation);}
  }
  @override void dispose(){_disposed=true;_generation++;_disconnect();super.dispose();}
}

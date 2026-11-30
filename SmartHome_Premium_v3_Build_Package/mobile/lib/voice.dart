import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'package:audioplayers/audioplayers.dart';
import 'package:record/record.dart';
import 'package:path_provider/path_provider.dart';
import 'config.dart';

class VoiceService {
  final recorder=AudioRecorder();final player=AudioPlayer();String? _path;bool _active=false;
  Future<void> start() async {if(!await recorder.hasPermission())throw StateError('Microphone permission required');final dir=await getTemporaryDirectory();_path='${dir.path}/voice_${DateTime.now().microsecondsSinceEpoch}.wav';
    await recorder.start(const RecordConfig(encoder:AudioEncoder.wav,sampleRate:16000,numChannels:1),path:_path!);_active=true;}
  Future<Map<String,dynamic>> finish(String base,String token,{bool playback=true}) async {if(!_active)throw StateError('Not recording');_active=false;final path=await recorder.stop();final client=HttpClient()..connectionTimeout=const Duration(seconds:5);
    try{if(path==null)throw StateError('No recording');final raw=await File(path).readAsBytes();if(raw.length>964096)throw StateError('Recording too long');final req=await client.postUrl(ConnectionConfig.endpoint(base,'voice'));req.followRedirects=false;req.headers.set('Authorization','Bearer $token');req.headers.contentType=ContentType('audio','wav');req.contentLength=raw.length;req.add(raw);
      final res=await req.close().timeout(const Duration(seconds:70));final body=await res.transform(utf8.decoder).join().timeout(const Duration(seconds:10));if(res.statusCode!=200)throw StateError('Voice request failed (${res.statusCode})');final result=jsonDecode(body) as Map<String,dynamic>;if(playback)await player.play(BytesSource(base64Decode(result['audio_wav_b64'] as String),mimeType:'audio/wav'));return result;
    }finally{client.close(force:true);await _delete();}}
  Future<void> _delete() async {final p=_path;_path=null;if(p!=null){try{await File(p).delete();}catch(_){}}}
  Future<void> cancel() async {if(_active){_active=false;await recorder.cancel();}await _delete();}
  Future<void> dispose() async {await cancel();await recorder.dispose();await player.dispose();}
}

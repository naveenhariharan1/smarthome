import 'dart:convert';
import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_secure_storage/flutter_secure_storage.dart';
import 'home_state.dart';
final preferencesProvider=ChangeNotifierProvider<Preferences>((ref)=>Preferences());
class Preferences extends ChangeNotifier {
  static const storage=FlutterSecureStorage();
  final aliases=Map<String,String>.of(deviceNames);
  bool haptic=true,playback=true,gasVibration=true,autoBle=true;
  bool disposed=false;
  Preferences(){load();}
  Future<void> load() async {try{final raw=await storage.read(key:'uiPreferences');if(raw==null||disposed)return;final j=jsonDecode(raw) as Map;for(final k in aliases.keys){if(j['aliases']?[k] is String)aliases[k]=j['aliases'][k];}haptic=j['haptic']!=false;playback=j['playback']!=false;gasVibration=j['gasVibration']!=false;autoBle=j['autoBle']!=false;notifyListeners();}catch(_) {}}
  Future<void> save() async {notifyListeners();await storage.write(key:'uiPreferences',value:jsonEncode({'aliases':aliases,'haptic':haptic,'playback':playback,'gasVibration':gasVibration,'autoBle':autoBle}));}
  @override void dispose(){disposed=true;super.dispose();}
}

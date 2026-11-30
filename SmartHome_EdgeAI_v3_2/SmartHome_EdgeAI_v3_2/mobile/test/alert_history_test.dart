import 'package:flutter_test/flutter_test.dart';
import 'package:smarthome/safety_page.dart';
void main(){
 test('alert transitions, acknowledgement and demo isolation',(){
  final h=AlertHistory();
  void update(bool gas,{bool demo=false})=>h.update(demo:demo,online:true,gas:gas,motion:false,c3:false);
  update(true);update(true);expect(h.events.length,1);
  h.events.first.read=true;update(true);expect(h.events.first.read,true);
  update(false);update(true);expect(h.events.length,2);
  update(true,demo:true);expect(h.events.length,1);expect(h.events.first.read,false);
 });
}

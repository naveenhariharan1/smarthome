import 'package:flutter/material.dart';
import 'ui_tokens.dart';

/// Foreground, session-only history. Acknowledging an event does not clear an active hazard.
class HomeAlert {
  HomeAlert(this.title, this.critical) : time = DateTime.now();
  final String title;
  final bool critical;
  final DateTime time;
  bool read = false;
}
class AlertHistory {
  bool? _demo;
  final events = <HomeAlert>[];
  Map<String,bool> _previous = {};
  void update({required bool demo,required bool online,required bool gas,required bool motion,required bool c3}) {
    if (_demo != demo) { events.clear(); _previous = {}; _demo = demo; }
    final current = {'Gas / smoke warning':gas,'Motion detected':motion,'Home hub offline':!online,'Balcony node unavailable':c3};
    for (final e in current.entries) {
      if (e.value && _previous[e.key] != true) events.insert(0,HomeAlert(e.key,e.key == 'Gas / smoke warning'));
    }
    if (events.length > 100) events.removeRange(100,events.length);
    _previous=current;
  }
}
class SafetyPage extends StatefulWidget {
  const SafetyPage({super.key,required this.demo,required this.online,required this.snapshot,required this.gas,required this.gasAlert,required this.temperature,required this.humidity,required this.motion,required this.history});
  final bool demo,online,gasAlert;
  final Map<String,dynamic>? snapshot;
  final double? gas,temperature,humidity;
  final bool? motion;
  final AlertHistory history;
  @override State<SafetyPage> createState()=>_SafetyPageState();
}
class _SafetyPageState extends State<SafetyPage> {
  double? read(String key) {
    final sensors=widget.snapshot?['sensors'];
    final d=sensors is Map?sensors[key]:null;
    final v=d is Map && d['available']!=false && d['valid']!=false?d['value']:null;
    return v is num && v.isFinite?v.toDouble():null;
  }
  String fmt(double? n,String unit)=>n==null?'—':'${n.toStringAsFixed(n%1==0?0:1)} $unit';
  Widget tile(IconData icon,String label,String value,String detail,Color color)=>Panel(child:Column(crossAxisAlignment:CrossAxisAlignment.start,mainAxisAlignment:MainAxisAlignment.center,children:[Icon(icon,color:color),const SizedBox(height:8),Text(label,style:const TextStyle(color:muted)),Text(value,style:const TextStyle(fontSize:22,fontWeight:FontWeight.bold)),Text(widget.online?detail:'Stale / unavailable',style:TextStyle(color:widget.online?color:muted,fontSize:12))]));
  @override Widget build(BuildContext context) {
    final temp=widget.demo?widget.temperature:read('temperature');
    final humidity=widget.demo?widget.humidity:read('humidity');
    final gas=widget.gas; final motion=widget.motion;
    final missing=[temp,humidity,gas,motion].where((v)=>v==null).length;
    final alert=widget.online&&widget.gasAlert;
    final color=alert?danger:!widget.online||missing>0?amber:mint;
    final events=widget.history.events;
    return ListView(padding:const EdgeInsets.all(16),children:[
      if(widget.demo) const Text('DEMO • No hardware connected',style:TextStyle(color:amber)),
      Panel(child:Column(crossAxisAlignment:CrossAxisAlignment.start,children:[Icon(alert?Icons.warning_amber:Icons.shield_outlined,color:color,size:34),const SizedBox(height:10),Text(alert?'Gas / smoke warning':!widget.online?'Monitoring offline':missing>0?'Sensor setup incomplete':'Monitoring active',style:TextStyle(color:color,fontSize:22,fontWeight:FontWeight.bold)),const SizedBox(height:6),Text(alert?'High gas reading. Move to safety; do not operate electrical switches in a suspected gas leak.':!widget.online?'Live safety readings unavailable.':missing>0?'$missing of 4 readings unavailable.':'Live readings available. Not a certified alarm.')])),
      section('LIVE ENVIRONMENT'),LayoutBuilder(builder:(c,b)=>GridView.count(crossAxisCount:b.maxWidth>680?4:2,shrinkWrap:true,physics:const NeverScrollableScrollPhysics(),mainAxisExtent:155,mainAxisSpacing:10,crossAxisSpacing:10,children:[tile(Icons.thermostat,'Temperature',fmt(temp,'°C'),temp==null?'Not available':temp<20?'Cool':temp<=28?'Comfortable':'Warm',temp==null?muted:blue),tile(Icons.water_drop_outlined,'Humidity',fmt(humidity,'%'),humidity==null?'Not available':humidity>=40&&humidity<=60?'Comfort range':'Outside 40–60%',humidity==null?muted:blue),tile(Icons.air,'Gas / smoke',fmt(gas,'ppm'),gas==null?'Not available':alert?'Gas alert':gas<1000?'Low reading':'Elevated',gas==null?muted:alert?danger:gas>=1000?amber:mint),tile(Icons.sensors,'PIR motion',motion==null?'—':motion?'Detected':'Clear',motion==null?'Not available':motion?'Motion detected':'No motion',motion==null?muted:motion?amber:mint)])),
      section('ALERT HISTORY'),Row(children:[Expanded(child:Text('${events.where((e)=>!e.read).length} unread • This session',style:const TextStyle(color:muted))),TextButton(onPressed:events.any((e)=>!e.read)?()=>setState((){for(final e in events){e.read=true;}}):null,child:const Text('Mark all read'))]),
      if(events.isEmpty)const Panel(child:Text('No alerts recorded in this session.')),
      for(final e in events)Padding(padding:const EdgeInsets.only(bottom:8),child:Panel(child:ListTile(contentPadding:EdgeInsets.zero,leading:Icon(Icons.notifications_none,color:e.critical?danger:amber),title:Text(e.title),subtitle:Text('${TimeOfDay.fromDateTime(e.time).format(context)} • ${e.read?'Read':'New'}')))),
      const Text('Motion alone does not establish intrusion. Background emergency notifications are not active.',style:TextStyle(color:muted,fontSize:12)),
    ]);
  }
}

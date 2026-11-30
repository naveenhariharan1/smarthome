import 'package:flutter/material.dart';
import 'home_state.dart';
import 'ui_tokens.dart';
import 'studio_art.dart';

/// Dashboard renders the current transport state; it never infers a healthy
/// sensor from an absent value. Hardware validity flags take precedence.
class Dashboard extends StatelessWidget {
  const Dashboard({super.key, required this.demo, required this.online,
    required this.route, required this.ip, required this.latency,
    required this.ble, required this.voiceState, required this.snapshot,
    required this.gas, required this.gasAlert, required this.names,
    required this.error, required this.actual, required this.shown,
    required this.pending, required this.onToggle, required this.onSafety, this.demoTemperature,
    this.demoHumidity, this.demoMotion, this.simulator});
  final bool demo, online, ble, gasAlert;
  final String route, voiceState, error;
  final String? ip;
  final int? latency;
  final Map<String,dynamic>? snapshot;
  final double? gas, demoTemperature, demoHumidity;
  final bool? demoMotion;
  final Map<String,String> names;
  final bool? Function(String) actual, shown;
  final Set<String> pending;
  final void Function(String,bool) onToggle;
  final VoidCallback onSafety;
  final Widget? simulator;

  Map? sensorData(String key) {
    final sensors = snapshot?['sensors'];
    if (sensors is! Map || sensors[key] is! Map) return null;
    final data = sensors[key] as Map;
    if (data['available'] == false || data['valid'] == false) return null;
    return data;
  }
  double? reading(String key) {
    final v = sensorData(key)?['value'];
    return v is num && v.isFinite ? v.toDouble() : null;
  }
  Future<void> allOff(BuildContext context) async {
    final yes = await showDialog<bool>(context: context, builder: (c) => AlertDialog(
      title: const Text('Turn all appliances off?'),
      content: const Text('Only reachable appliances without a pending command will receive OFF. Check each final state; unavailable appliances may remain on.'),
      actions: [TextButton(onPressed: () => Navigator.pop(c,false),child: const Text('Cancel')),
        FilledButton(onPressed: () => Navigator.pop(c,true),child: const Text('Turn off'))]));
    if (yes == true && context.mounted) {
      for (final id in deviceNames.keys) {
        if (actual(id) != null && actual(id) != false && !pending.contains(id)) onToggle(id,false);
      }
    }
  }
  @override
  Widget build(BuildContext context) {
    final temp = demo ? demoTemperature : reading('temperature');
    final humidity = demo ? demoHumidity : reading('humidity');
    final gasValue = demo ? gas : reading('gas');
    final motionData = sensorData('motion')?['detected'];
    final motion = demo ? demoMotion : motionData is bool ? motionData : null;
    final warning = online && gasValue != null && gasAlert;
    final missing = [temp,humidity,gasValue,motion].where((v)=>v==null).length;
    final active = deviceNames.keys.where((id)=>actual(id)==true).length;
    final unknown = deviceNames.keys.where((id)=>actual(id)==null).length;
    return ListView(padding: const EdgeInsets.fromLTRB(16,8,16,24), children: [
      if (demo) const Padding(padding: EdgeInsets.only(bottom:10),child:Pill('DEMO • no hardware connected',amber)),
      Container(padding:const EdgeInsets.all(20),decoration:BoxDecoration(
        gradient:const LinearGradient(colors:[Color(0xff342B4B),Color(0xff76658D)],begin:Alignment.topLeft,end:Alignment.bottomRight),
        borderRadius:BorderRadius.circular(28)),child:Column(crossAxisAlignment:CrossAxisAlignment.start,children:[
        Row(children:[const Expanded(child:Text('Your space',style:TextStyle(color:Colors.white70,fontSize:14,fontWeight:FontWeight.w600))),Container(padding:const EdgeInsets.symmetric(horizontal:10,vertical:5),decoration:BoxDecoration(color:Colors.white.withOpacity(.18),borderRadius:BorderRadius.circular(20)),child:Text(online?(route.isEmpty?'Connected':route):'Offline',style:const TextStyle(color:Colors.white,fontSize:12,fontWeight:FontWeight.w600)))]),
        const SizedBox(height:12),Row(children:[Expanded(child:Column(crossAxisAlignment:CrossAxisAlignment.start,children:[Text(online?'$active / 5':'Offline',style:const TextStyle(fontSize:36,fontWeight:FontWeight.w800,color:Colors.white,letterSpacing:-1.5)),Text(online?(unknown>0?'$unknown unknown appliance states':'Appliances on'):'Live control unavailable',style:const TextStyle(color:Colors.white,fontSize:13))])),const SizedBox(width:10),const SizedBox(width:100,height:86,child:StudioArt(kind:5,active:true))]),
        const SizedBox(height:15),const Divider(color:Colors.white24),const SizedBox(height:4),
        Row(children:[Expanded(child:_Link(Icons.wifi,'Connection',online?(latency==null?'Connected':'$latency ms'):'Offline',Colors.white)),Expanded(child:_Link(Icons.graphic_eq,'Assistant',online?voiceState:'Unavailable',Colors.white))]),
      ])),
      const SizedBox(height:12),Text('Hub IP: ${ip??'Not reported'}',style:const TextStyle(color:muted,fontSize:12)),
      ])),
      const SizedBox(height:12),
      Panel(child:Row(crossAxisAlignment:CrossAxisAlignment.start,children:[Icon(warning?Icons.warning_amber:Icons.shield_outlined,color:warning?danger:!online||missing>0?amber:mint,size:28),const SizedBox(width:12),Expanded(child:Column(crossAxisAlignment:CrossAxisAlignment.start,children:[
        Text(warning?'Gas / smoke warning':!online?'Monitoring offline':missing>0?'Sensor setup incomplete':'Environmental monitoring',style:const TextStyle(fontWeight:FontWeight.w700)),
        const SizedBox(height:4),Text(warning?'High gas reading. Follow gas emergency guidance.':!online?'Live safety readings are unavailable.':missing>0?'$missing of 4 readings unavailable. Missing sensors are not safe readings.':'MQ-2 is not a certified gas or smoke alarm.',style:const TextStyle(color:muted,fontSize:12))]))])),
      Align(alignment:Alignment.centerRight,child:TextButton.icon(onPressed:onSafety,icon:const Icon(Icons.shield_outlined,size:18),label:const Text('View safety & alerts'))),
      if(error.isNotEmpty) Padding(padding:const EdgeInsets.only(top:8),child:Text(error,style:const TextStyle(color:amber))),
      section('Your devices'),
      Row(children:[Expanded(child:Text(online?'$active on • $unknown unknown':'Controls locked while offline',style:const TextStyle(color:muted,fontSize:12))),OutlinedButton.icon(onPressed:online&&deviceNames.keys.any((id)=>actual(id)==true&&!pending.contains(id))?()=>allOff(context):null,icon:const Icon(Icons.power_settings_new,size:16),label:const Text('All off'))]),
      const SizedBox(height:8),
      LayoutBuilder(builder:(context, constraints) {
        final scale=MediaQuery.textScalerOf(context).scale(14)/14;
        Widget tile(String id,{double? height}) => _Appliance(name:names[id]??deviceNames[id]!,id:id,online:online,actual:actual(id),shown:shown(id),pending:pending.contains(id),onChanged:(v)=>onToggle(id,v),height:height);
        if (constraints.maxWidth<300 || scale>1.2) {
          return Column(children:[for(final id in deviceNames.keys) Padding(padding:const EdgeInsets.only(bottom:10),child:tile(id))]);
        }
        return Column(children:[
          Row(crossAxisAlignment:CrossAxisAlignment.start,children:[Expanded(flex:112,child:tile('device1',height:262)),const SizedBox(width:10),Expanded(flex:100,child:Column(children:[tile('device2',height:126),const SizedBox(height:10),tile('device3',height:126)]))]),
          const SizedBox(height:10),Row(children:[Expanded(flex:112,child:tile('device4',height:168)),const SizedBox(width:10),Expanded(flex:100,child:tile('device5',height:168))]),
        ]);
      }),
      if(simulator!=null) ...[section('DEMO LAB'),simulator!],
    ]);
  }
}
class _Link extends StatelessWidget {
  const _Link(this.icon,this.label,this.value,this.color);
  final IconData icon; final String label,value; final Color color;
  @override Widget build(BuildContext context)=>Column(crossAxisAlignment:CrossAxisAlignment.start,children:[Icon(icon,color:color,size:19),const SizedBox(height:5),Text(label,style:const TextStyle(color:Colors.white70,fontSize:11)),Text(value,style:TextStyle(color:color,fontSize:12,fontWeight:FontWeight.w600),maxLines:1,overflow:TextOverflow.ellipsis)]);
}
class _Appliance extends StatelessWidget {
  const _Appliance({required this.name,required this.id,required this.online,required this.actual,required this.shown,required this.pending,required this.onChanged,this.height});
  final String name,id; final bool online,pending; final bool? actual,shown; final ValueChanged<bool> onChanged; final double? height;
  @override Widget build(BuildContext context){
    final enabled=online&&actual!=null&&!pending;
    final on=shown==true&&online&&actual!=null;
    final status=pending?'Applying…':actual==null?'Unavailable':!online?'Last known: ${actual==true?'On':'Off'}':actual==true?'On':'Off';
    final index=deviceNames.keys.toList().indexOf(id);
    final reduce=MediaQuery.disableAnimationsOf(context);
    final colors=on?studioOn[index]:studioOff[index];
    final tall=id=='device1'&&height!=null;
    final compact=height!=null&&height! < 140;
    final controls=Row(children:[Expanded(child:Text(['01 / BEDROOM','02 / BALCONY','03 / KITCHEN','04 / BEDROOM','05 / LIVING'][index],style:const TextStyle(fontSize:9,fontWeight:FontWeight.w800,letterSpacing:.4,color:muted),maxLines:2)),if(actual==null)const Icon(Icons.link_off,color:muted)else Semantics(label:name,child:Switch(value:shown??false,onChanged:enabled?onChanged:null))]);
    final label=Column(crossAxisAlignment:CrossAxisAlignment.start,mainAxisSize:MainAxisSize.min,children:[Text(name,style:const TextStyle(fontSize:15,fontWeight:FontWeight.w700,color:ink),maxLines:height==null?null:2,overflow:height==null?null:TextOverflow.ellipsis),const SizedBox(height:4),Row(children:[Container(width:6,height:6,decoration:BoxDecoration(color:on&&!pending?mint:muted,shape:BoxShape.circle)),const SizedBox(width:5),Expanded(child:Text('$status${id=='device2'?' · Wireless':''}',style:TextStyle(color:pending?amber:muted,fontSize:11),maxLines:height==null?null:2,overflow:height==null?null:TextOverflow.ellipsis))])]);
    return AnimatedContainer(duration:reduce?Duration.zero:const Duration(milliseconds:280),curve:Curves.easeOutCubic,height:height,padding:const EdgeInsets.all(12),decoration:BoxDecoration(gradient:LinearGradient(colors:colors,begin:Alignment.topLeft,end:Alignment.bottomRight),border:Border.all(color:colors.last),borderRadius:BorderRadius.circular(25),boxShadow:const [BoxShadow(color:Color(0x0C393348),blurRadius:13,offset:Offset(0,5))]),child:height==null?Column(crossAxisAlignment:CrossAxisAlignment.start,children:[controls,Row(children:[Expanded(child:label),SizedBox(width:78,height:76,child:StudioArt(kind:index,active:on))])]):Stack(children:[Positioned(top:tall?43:compact?19:30,right:tall?0:0,left:tall?0:null,width:tall?null:compact?72:106,height:tall?154:compact?65:94,child:IgnorePointer(child:AnimatedScale(scale:on?1:.94,duration:reduce?Duration.zero:const Duration(milliseconds:260),curve:Curves.easeOutCubic,child:StudioArt(kind:index,active:on)))),Align(alignment:Alignment.topCenter,child:controls),Align(alignment:Alignment.bottomLeft,child:label)]));
  }
}

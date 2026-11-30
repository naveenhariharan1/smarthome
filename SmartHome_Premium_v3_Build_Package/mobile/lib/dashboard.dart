import 'package:flutter/material.dart';
import 'home_state.dart';
import 'ui_tokens.dart';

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
        gradient:const LinearGradient(colors:[Color(0xff2448C5),Color(0xff5479E3)],begin:Alignment.topLeft,end:Alignment.bottomRight),
        borderRadius:BorderRadius.circular(28)),child:Column(crossAxisAlignment:CrossAxisAlignment.start,children:[
        Row(children:[const Expanded(child:Text('Your space',style:TextStyle(color:Colors.white70,fontSize:14,fontWeight:FontWeight.w600))),Container(padding:const EdgeInsets.symmetric(horizontal:10,vertical:5),decoration:BoxDecoration(color:Colors.white.withOpacity(.18),borderRadius:BorderRadius.circular(20)),child:Text(online?(route.isEmpty?'Connected':route):'Offline',style:const TextStyle(color:Colors.white,fontSize:12,fontWeight:FontWeight.w600)))]),
        const SizedBox(height:12),Row(children:[Expanded(child:Column(crossAxisAlignment:CrossAxisAlignment.start,children:[Text(online?'$active / 5':'Offline',style:const TextStyle(fontSize:36,fontWeight:FontWeight.w800,color:Colors.white,letterSpacing:-1.5)),Text(online?(unknown>0?'$unknown unknown appliance states':'Appliances on'):'Live control unavailable',style:const TextStyle(color:Colors.white,fontSize:13))])),const SizedBox(width:10),const Icon(Icons.home_rounded,size:70,color:Color(0xffD4DFFF))]),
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
        final columns=constraints.maxWidth>=650&&scale<=1.2?3:constraints.maxWidth>=300&&scale<=1.2?2:1;
        return Wrap(spacing:10,runSpacing:10,children:[for(final id in deviceNames.keys) SizedBox(width:id=='device5'&&columns==2?constraints.maxWidth:(constraints.maxWidth-10*(columns-1))/columns,child:_Appliance(name:names[id]??deviceNames[id]!,id:id,online:online,actual:actual(id),shown:shown(id),pending:pending.contains(id),onChanged:(v)=>onToggle(id,v)))]);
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
  const _Appliance({required this.name,required this.id,required this.online,required this.actual,required this.shown,required this.pending,required this.onChanged});
  final String name,id; final bool online,pending; final bool? actual,shown; final ValueChanged<bool> onChanged;
  @override Widget build(BuildContext context){
    final enabled=online&&actual!=null&&!pending;
    final on=shown==true&&online;
    final status=pending?'Applying…':actual==null?'Unavailable':!online?'Last known: ${actual==true?'On':'Off'}':actual==true?'On':'Off';
    final icon=icons[deviceNames.keys.toList().indexOf(id)];
    final index=deviceNames.keys.toList().indexOf(id);
    if(id=='device5')return Panel(padding:const EdgeInsets.symmetric(horizontal:13,vertical:10),child:Row(children:[Container(width:43,height:43,decoration:BoxDecoration(color:on?roomColors[index]:bg,borderRadius:BorderRadius.circular(15)),child:Icon(icon,color:on?ink:muted)),const SizedBox(width:10),Expanded(child:Column(crossAxisAlignment:CrossAxisAlignment.start,children:[Text(name,style:const TextStyle(fontWeight:FontWeight.w700,color:ink)),Text(status,style:TextStyle(color:pending?amber:muted,fontSize:12))])),if(actual==null)const Icon(Icons.link_off,color:muted)else Semantics(label:name,child:Switch(value:shown??false,onChanged:enabled?onChanged:null))]));
    return AnimatedContainer(duration:MediaQuery.disableAnimationsOf(context)?Duration.zero:const Duration(milliseconds:180),padding:const EdgeInsets.all(13),decoration:BoxDecoration(color:on?roomColors[index]:surface,border:Border.all(color:on?roomColors[index]:edge),borderRadius:BorderRadius.circular(23)),child:Column(crossAxisAlignment:CrossAxisAlignment.start,children:[
      Row(children:[Container(width:43,height:43,decoration:BoxDecoration(color:on?Colors.white.withOpacity(.7):bg,borderRadius:BorderRadius.circular(15)),child:id=='device4'?_Fan(active:on):Icon(icon,color:on?ink:muted)),const Spacer(),if(actual==null)const Icon(Icons.link_off,color:muted)else Semantics(label:name,child:Switch(value:shown??false,onChanged:enabled?onChanged:null))]),
      const SizedBox(height:12),Text(name,style:const TextStyle(fontSize:15,fontWeight:FontWeight.w700,color:ink)),const SizedBox(height:5),Text(status,style:TextStyle(color:pending?amber:on?ink:muted,fontSize:12)),
      if(id=='device2')const Text('Wireless',style:TextStyle(color:muted,fontSize:11)),
    ]));
  }
}
class _Fan extends StatefulWidget {
  const _Fan({required this.active}); final bool active;
  @override State<_Fan> createState()=>_FanState();
}
class _FanState extends State<_Fan> with SingleTickerProviderStateMixin {
  late final AnimationController controller=AnimationController(vsync:this,duration:const Duration(seconds:2));
  @override void didChangeDependencies(){super.didChangeDependencies();sync();}
  @override void didUpdateWidget(_Fan old){super.didUpdateWidget(old);sync();}
  void sync(){if(widget.active&&!MediaQuery.of(context).disableAnimations){if(!controller.isAnimating)controller.repeat();}else{controller.stop();}}
  @override void dispose(){controller.dispose();super.dispose();}
  @override Widget build(BuildContext context)=>RotationTransition(turns:controller,child:Icon(Icons.toys_outlined,color:widget.active?mint:muted));
}

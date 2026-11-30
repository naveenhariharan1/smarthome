import 'package:flutter/material.dart';

// Porcelain / indigo design system. Semantic colors stay distinct from brand.
const bg=Color(0xffF6F5F1),surface=Color(0xffFFFFFF),edge=Color(0xffE5E5E1),mint=Color(0xff167451),muted=Color(0xff58636F),amber=Color(0xff925015),danger=Color(0xffB3263B),blue=Color(0xff3458BD),ink=Color(0xff22252E),brand=Color(0xff4E416E),onBrand=Colors.white;
const icons=[Icons.lightbulb_outline,Icons.balcony,Icons.lightbulb_outline,Icons.air,Icons.weekend_outlined];
const roomColors=[Color(0xffF8E7C5),Color(0xffDBEFE7),Color(0xffF8E7C5),Color(0xffDDE8FF),Color(0xffEAE2FA)];
class Panel extends StatelessWidget {
  final Widget child; final EdgeInsets padding;
  const Panel({super.key,required this.child,this.padding=const EdgeInsets.all(16)});
  @override Widget build(BuildContext c)=>Container(padding:padding,decoration:BoxDecoration(color:surface,border:Border.all(color:edge),borderRadius:BorderRadius.circular(22),boxShadow:const [BoxShadow(color:Color(0x08182338),blurRadius:15,offset:Offset(0,5))]),child:child);
}
class Pill extends StatelessWidget {
  final String text; final Color color;
  const Pill(this.text,this.color,{super.key});
  @override Widget build(BuildContext c)=>Container(padding:const EdgeInsets.symmetric(horizontal:10,vertical:6),decoration:BoxDecoration(color:color.withOpacity(.10),borderRadius:BorderRadius.circular(30)),child:Text(text,style:TextStyle(fontSize:12,fontWeight:FontWeight.w700,color:color)));
}
Widget section(String s)=>Padding(padding:const EdgeInsets.only(top:22,bottom:10),child:Text(s,style:const TextStyle(fontSize:15,fontWeight:FontWeight.w700,color:ink)));

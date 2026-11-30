import 'dart:math' as math;
import 'package:flutter/material.dart';

const studioOn = [[Color(0xffFBEBCC),Color(0xffE7C689)],[Color(0xffE4F0E6),Color(0xffC7DBCD)],[Color(0xffFFF1CF),Color(0xffECD4B3)],[Color(0xffECE9FF),Color(0xffD2C9F3)],[Color(0xffF1E3F3),Color(0xffDCCCCF)]];
const studioOff = [[Color(0xffFFF8EB),Color(0xffEEE8DD)],[Color(0xffF5FAF5),Color(0xffE4EAE3)],[Color(0xffFFFFFF),Color(0xffF0E8DF)],[Color(0xffF5F3FC),Color(0xffE9E7F2)],[Color(0xffFFFFFF),Color(0xffEAE6EF)]];

/// Original resolution-independent appliance art. Only the fan needs a ticker.
class StudioArt extends StatefulWidget {
  const StudioArt({super.key,required this.kind,required this.active});
  final int kind; final bool active;
  @override State<StudioArt> createState()=>_StudioArtState();
}
class _StudioArtState extends State<StudioArt> with SingleTickerProviderStateMixin {
  late final AnimationController _spin=AnimationController(vsync:this,duration:const Duration(milliseconds:1700));
  void _sync(){if(widget.kind==3&&widget.active&&!MediaQuery.disableAnimationsOf(context)){if(!_spin.isAnimating)_spin.repeat();}else{_spin.stop();}}
  @override void didChangeDependencies(){super.didChangeDependencies();_sync();}
  @override void didUpdateWidget(covariant StudioArt oldWidget){super.didUpdateWidget(oldWidget);_sync();}
  @override void dispose(){_spin.dispose();super.dispose();}
  @override Widget build(BuildContext context)=>RepaintBoundary(child:CustomPaint(painter:_ArtPainter(widget.kind,widget.active,_spin)));
}
class _ArtPainter extends CustomPainter {
  _ArtPainter(this.kind,this.active,this.spin):super(repaint:spin);
  final int kind; final bool active; final Animation<double> spin;
  static const dark=Color(0xff61566F);
  void oval(Canvas c,double x,double y,double w,double h,Color color)=>c.drawOval(Rect.fromLTWH(x,y,w,h),Paint()..color=color);
  void line(Canvas c,double x,double y,double x2,double y2,Color color,[double width=3])=>c.drawLine(Offset(x,y),Offset(x2,y2),Paint()..color=color..strokeWidth=width..strokeCap=StrokeCap.round);
  void rect(Canvas c,double x,double y,double w,double h,Color color,[double r=0])=>c.drawRRect(RRect.fromRectAndRadius(Rect.fromLTWH(x,y,w,h),Radius.circular(r)),Paint()..color=color);
  void path(Canvas c,List<Offset> points,Paint paint){final p=Path()..addPolygon(points,true);c.drawPath(p,paint);}
  Paint shade(Rect r)=>Paint()..shader=LinearGradient(begin:Alignment.topLeft,end:Alignment.bottomRight,colors:active?[const Color(0xffFFF4D1),const Color(0xffD0A250)]:[Colors.white,const Color(0xffAAB0BF)]).createShader(r);
  @override void paint(Canvas c,Size s){
    final scale=math.min(s.width/160,s.height/140);c.save();c.translate((s.width-160*scale)/2,(s.height-140*scale)/2);c.scale(scale);
    final glow=active?const Color(0xffFFE6A6):const Color(0xffE3E5EB);
    oval(c,33,122,94,13,const Color(0x15352A4A));
    switch(kind){
      case 0:
        line(c,80,4,80,32,dark);rect(c,67,28,26,20,dark,4);
        final p=Path()..moveTo(38,88)..cubicTo(38,57,55,39,80,39)..cubicTo(105,39,122,57,122,88)..close();
        c.drawPath(p,shade(const Rect.fromLTWH(38,39,84,49)));oval(c,38,79,84,18,glow);oval(c,67,84,26,22,glow);
        if(active){line(c,43,100,25,125,const Color(0xffEAB44F),3);line(c,117,100,135,125,const Color(0xffEAB44F),3);line(c,80,112,80,128,const Color(0xffEAB44F),3);}break;
      case 1:
        rect(c,34,52,92,55,const Color(0xffD6DDD5),6);rect(c,43,59,74,42,const Color(0xffEFF1E9));line(c,80,59,80,101,const Color(0xff9CA9A0));line(c,43,80,117,80,const Color(0xff9CA9A0));path(c,const [Offset(26,52),Offset(80,18),Offset(134,52)],Paint()..color=const Color(0xff657B70));oval(c,73,34,14,14,glow);rect(c,26,107,108,7,const Color(0xffA6A6AE));break;
      case 2:
        line(c,80,11,80,32,dark,4);rect(c,60,29,40,25,dark,9);path(c,const [Offset(56,50),Offset(104,50),Offset(118,76),Offset(42,76)],shade(const Rect.fromLTWH(42,50,76,26)));oval(c,42,68,76,16,glow);if(active)path(c,const [Offset(64,83),Offset(96,83),Offset(112,114),Offset(48,114)],Paint()..color=glow.withOpacity(.6));break;
      case 3:
        line(c,80,99,80,122,dark,7);line(c,57,125,103,125,dark,7);oval(c,35,16,90,90,const Color(0xff8E85B7));oval(c,38,19,84,84,const Color(0xffEAE9F6));c.save();c.translate(80,61);c.rotate(spin.value*2*math.pi);for(var i=0;i<3;i++){c.save();c.rotate(i*2*math.pi/3);final blade=Path()..moveTo(0,0)..cubicTo(-20,-17,-17,-36,-3,-36)..cubicTo(13,-36,22,-17,7,-2)..close();c.drawPath(blade,Paint()..shader=const LinearGradient(colors:[Color(0xffBDB4EB),Color(0xff72659E)]).createShader(const Rect.fromLTWH(-20,-36,42,36)));c.restore();}oval(c,-8,-8,16,16,dark);c.restore();break;
      case 4:
        line(c,80,76,80,121,dark,5);line(c,58,124,102,124,dark,5);path(c,const [Offset(57,25),Offset(103,25),Offset(124,75),Offset(36,75)],shade(const Rect.fromLTWH(36,25,88,50)));oval(c,36,67,88,16,glow);line(c,80,84,80,96,dark,2);break;
      case 5:
        path(c,const [Offset(24,60),Offset(80,15),Offset(136,60),Offset(136,120),Offset(24,120)],Paint()..color=const Color(0xffD9D0EF));path(c,const [Offset(12,60),Offset(80,6),Offset(148,60),Offset(138,70),Offset(80,24),Offset(22,70)],Paint()..color=const Color(0xffF8F4FF));rect(c,89,83,27,37,const Color(0xff8B78B5));rect(c,40,67,33,31,const Color(0xffFFE8B1),5);line(c,56.5,67,56.5,98,const Color(0xffC9AC7B),2);line(c,40,82,73,82,const Color(0xffC9AC7B),2);break;
    }c.restore();
  }
  @override bool shouldRepaint(covariant _ArtPainter old)=>kind!=old.kind||active!=old.active||spin!=old.spin;
}

import 'dart:math' as math;
import 'package:flutter/material.dart';
import 'ui_tokens.dart';

/// A short visual introduction, independent of network or hardware state.
/// The existing application initializes underneath it, without input access.
class LaunchIntro extends StatefulWidget {
  const LaunchIntro({super.key, required this.child});
  final Widget child;

  @override
  State<LaunchIntro> createState() => _LaunchIntroState();
}

class _LaunchIntroState extends State<LaunchIntro>
    with SingleTickerProviderStateMixin {
  late final AnimationController _animation;
  bool _finished = false;
  bool _started = false;

  @override
  void initState() {
    super.initState();
    _animation = AnimationController(
      vsync: this,
      duration: const Duration(milliseconds: 1800),
    )..addStatusListener((status) {
        if (status == AnimationStatus.completed) _finish();
      });
  }

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (_started) return;
    _started = true;
    if (MediaQuery.disableAnimationsOf(context)) {
      _finished = true;
    } else {
      _animation.forward();
    }
  }

  void _finish() {
    if (!mounted || _finished) return;
    _animation.stop();
    setState(() => _finished = true);
  }

  @override
  void dispose() {
    _animation.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => Stack(
        fit: StackFit.expand,
        children: [
          ExcludeSemantics(
            excluding: !_finished,
            child: ExcludeFocus(
              excluding: !_finished,
              child: IgnorePointer(ignoring: !_finished, child: widget.child),
            ),
          ),
          if (!_finished)
            Positioned.fill(
              child: Material(
                color: bg,
                child: SafeArea(
                  child: AnimatedBuilder(
                    animation: _animation,
                    builder: (context, _) {
                      final t = _animation.value;
                      final reveal = Curves.easeOutCubic.transform(
                        (t * 2.4).clamp(0.0, 1.0).toDouble(),
                      );
                      final opacity = (1 - ((t - .84) / .16)
                              .clamp(0.0, 1.0)).toDouble();
                      return Opacity(
                        opacity: opacity,
                        child: Stack(
                          children: [
                            Center(
                              child: Padding(
                                padding: const EdgeInsets.fromLTRB(24, 24, 24, 56),
                                child: FittedBox(
                                  fit: BoxFit.scaleDown,
                                  child: Column(
                                  mainAxisSize: MainAxisSize.min,
                                  children: [
                                    SizedBox(
                                      height: 232,
                                      width: 232,
                                      child: Stack(
                                        alignment: Alignment.center,
                                        children: [
                                          CustomPaint(
                                            size: const Size(232, 232),
                                            painter: _SignalPainter(t),
                                          ),
                                          Transform.scale(
                                            scale: .78 + .22 * reveal,
                                            child: Image.asset(
                                              'assets/brand/mark.png',
                                              width: 216,
                                              height: 216,
                                              excludeFromSemantics: true,
                                            ),
                                          ),
                                        ],
                                      ),
                                    ),
                                    const Text('SmartHome',
                                      textAlign: TextAlign.center,
                                      style: TextStyle(fontSize: 36,
                                        fontWeight: FontWeight.w800,
                                        letterSpacing: -1.5)),
                                    const SizedBox(height: 7),
                                    const Text('CONTROL  /  CONNECT  /  PROTECT',
                                      textAlign: TextAlign.center,
                                      style: TextStyle(color: brand,
                                        fontWeight: FontWeight.w600,
                                        fontSize: 11, letterSpacing: 2.0)),
                                    const SizedBox(height: 32),
                                    SizedBox(width: 100,
                                      child: LinearProgressIndicator(
                                        value: t, minHeight: 2,
                                        color: brand, backgroundColor: edge,
                                        borderRadius: BorderRadius.circular(2),
                                        semanticsLabel: 'Intro animation',
                                      )),
                                    const SizedBox(height: 12),
                                    const Text('Opening your home controls',
                                      style: TextStyle(color: muted, fontSize: 12)),
                                  ],
                                  ),
                                ),
                              ),
                            ),
                            Positioned(bottom: 8, right: 16,
                              child: TextButton(onPressed: _finish,
                                child: const Text('Skip intro'))),
                          ],
                        ),
                      );
                    },
                  ),
                ),
              ),
            ),
        ],
      );
}

class _SignalPainter extends CustomPainter {
  const _SignalPainter(this.progress);
  final double progress;
  @override
  void paint(Canvas canvas, Size size) {
    final center = size.center(Offset.zero);
    final radius = size.shortestSide / 2;
    final track = Paint()..style = PaintingStyle.stroke
      ..strokeWidth = 1..color = brand.withOpacity(.13);
    canvas.drawCircle(center, radius * .91, track);
    canvas.drawCircle(center, radius * .76, track);
    for (var i = 0; i < 2; i++) {
      final phase = (progress * 1.5 + i * .5) % 1;
      final pulse = Paint()..style = PaintingStyle.stroke..strokeWidth = 1.5
        ..color = brand.withOpacity((1 - phase) * .38);
      canvas.drawCircle(center, radius * (.55 + phase * .42), pulse);
    }
    final angle = -math.pi / 2 + progress * 2 * math.pi;
    final arc = Paint()..style = PaintingStyle.stroke..strokeWidth = 2.5
      ..strokeCap = StrokeCap.round..color = brand;
    canvas.drawArc(Rect.fromCircle(center: center, radius: radius * .91),
      -math.pi / 2, progress * 2 * math.pi, false, arc);
    canvas.drawCircle(center + Offset(math.cos(angle), math.sin(angle)) * radius * .91,
      4, Paint()..color = brand);
  }
  @override
  bool shouldRepaint(covariant _SignalPainter oldDelegate) =>
    oldDelegate.progress != progress;
}

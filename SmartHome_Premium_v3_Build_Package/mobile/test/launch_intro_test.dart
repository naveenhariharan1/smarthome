import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:smarthome/launch_intro.dart';

void main() {
  Widget app({bool reduceMotion = false}) => MaterialApp(
    home: MediaQuery(
      data: MediaQueryData(disableAnimations: reduceMotion),
      child: const LaunchIntro(child: Scaffold(body: Text('Dashboard'))),
    ),
  );

  testWidgets('intro automatically reveals dashboard', (tester) async {
    await tester.pumpWidget(app());
    expect(find.text('Skip intro'), findsOneWidget);
    await tester.pump(const Duration(seconds: 2));
    await tester.pump();
    expect(find.text('Skip intro'), findsNothing);
    expect(find.text('Dashboard'), findsOneWidget);
  });

  testWidgets('intro can be skipped', (tester) async {
    await tester.pumpWidget(app());
    await tester.tap(find.text('Skip intro'));
    await tester.pump();
    expect(find.text('Skip intro'), findsNothing);
  });

  testWidgets('reduced motion bypasses intro', (tester) async {
    await tester.pumpWidget(app(reduceMotion: true));
    expect(find.text('Skip intro'), findsNothing);
  });
}

#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
flutter doctor -v
python3 mobile/bootstrap.py --android-only
(cd mobile && flutter analyze --no-fatal-infos --no-fatal-warnings && flutter test && flutter build apk --debug)
mkdir -p dist
cp mobile/build/app/outputs/flutter-apk/app-debug.apk dist/SmartHome-test.apk
printf 'APK: %s/dist/SmartHome-test.apk\n' "$PWD"

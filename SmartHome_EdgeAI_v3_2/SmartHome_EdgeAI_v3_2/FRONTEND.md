# SmartHome UI v2.3 — frontend-only iteration

Open `preview.html` in Chrome or another modern browser. It is a self-contained offline simulation; it does not open Bluetooth, a microphone, or a network connection. Use Home > Demo lab to change availability of the hub, C3 and sensors, switch LAN/cloud, and generate gas/motion readings. The demo starts with DHT22, MQ-2 and PIR disconnected. The example IP and states are fictional. Settings in this browser preview persist only for the current page session. Do not enter real credentials in the demo.

## v2.3 navigation and safety

Home is the everyday control screen. Safety displays environmental readings, explicit unavailable/stale states, and a bounded, session-only event history for gas, motion, hub offline and unavailable balcony node. Marking events read never resets an active hazard. Settings contains device labels and feedback preferences, with Wi-Fi provisioning and serial diagnostics in a separate advanced route and connection configuration collapsed by default. Previously remembered BLE hubs are retried by the existing foreground service; new hubs can be selected in Device setup. The demo starts with all three sensor modules disconnected. No server or firmware changes. Push/background notifications, persisted alert history and native runtime validation are not implemented in this iteration.

Design reference: https://github.com/nextlevelbuilder/ui-ux-pro-max-skill (README reviewed; external CLI not installed or executed). Applied consistent vector symbols, explicit text states, dark theme contrast, reduced-motion intro, and progressive disclosure. No claim of formal accessibility certification.

## v2.3 brand and startup experience

- Custom mint HomePulse mark combines a home silhouette, signal pulse, and circuit terminal. The editable SVG and opaque 1024px PNG are in `mobile/assets/brand/` (a copy of the full PNG is `app_icon.png`).
- The 1.8-second visual introduction is implemented with Flutter AnimationController, CustomPainter, an asset, and a progress line; it starts the existing dashboard underneath and can be skipped. Reduced-motion settings bypass it. Progress is animation time, not a network connection or sensor verification.
- The browser preview shows the introduction on startup; click the small home mark in the dashboard header to replay it. The browser app is still a simulator.
- `mobile/bootstrap.py` calls `install_brand.py` after scaffold creation. It installs Android legacy and adaptive launcher assets, Android 12+ launch theme, iOS app icon assets and static launch background. The native OS splash is static or system-controlled; the custom animation runs after Flutter starts. Actual native appearance/build depends on platform SDK and generated template and has not been tested here.
- Native widget tests are included for automatic dismissal, skip and reduced motion but require Flutter to execute. Browser intro tests: `python tests/test_intro.py`.
- No backend or ESP32 firmware changes.

## Native Flutter app

The `mobile` folder is a replacement for the `mobile` folder of SmartHome Edge-AI v2.0. Keep the old folder as a backup. The existing BLE, WebSocket, audio, configuration and preferences modules have been preserved. The server and firmware are not modified or included here. `dashboard.dart` separates the dashboard UI from the application shell; `ui_tokens.dart` centralizes shared colors and cards.

Install Flutter (Dart >=3.5), Android Studio and the Android SDK; on macOS also install Xcode for iOS. From this project root:

```sh
python mobile/bootstrap.py
cd mobile
flutter pub get
dart format lib test
flutter analyze
flutter test
flutter run
```

Open Settings and enable demo mode for native mock controls. Live mode is the default. The native app still contains the existing connection providers; the browser is the fully disconnected preview. The generated Android and iOS projects and signing setup are not included; bootstrap generates platform scaffolding. No Flutter SDK was available in the build environment, so native compilation and runtime are unverified.

## Design changes

- Appliance controls precede the sensor grid for quicker access.
- Home overview distinguishes LAN/cloud, BLE serial and hub voice status.
- Sensor nulls and explicit `available: false` or `valid: false` flags render unavailable. The backend must report missing/unconnected sensors accurately; a numeric zero alone cannot establish validity. A gas sensor is not a certified gas alarm.
- Unavailable appliance states do not appear as confirmed OFF. Offline controls are disabled. All-off is confirmed and skips unavailable/pending devices; final state must be verified.
- Browser simulation provides separate availability toggles for DHT22, MQ-2, PIR and C3, and an offline simulation.
- The terminal and settings continue to use the existing native service modules. Background alarm notifications and hardware latency remain outside this iteration.

## Verification

Browser interaction checks passed in Chromium via Playwright (see TEST-RESULTS.txt). Run `python tests/test_preview.py` with Python Playwright and Chromium installed at `/usr/bin/chromium` (adjust the executable path if needed). Native Flutter tests and hardware validation were not run.

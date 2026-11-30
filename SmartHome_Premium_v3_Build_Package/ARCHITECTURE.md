# SmartHome v2.0 — Edge-AI Edition

**Start here: [Edge-AI installation and integration](EDGE_AI_INTEGRATION.md).** This release extends the original v1.2 network and mobile foundation. The following legacy setup instructions remain applicable to the relay and Flutter app.

# SmartHome | Flutter + FastAPI + ESP32

Integrated release v1.2 — combines the v1.1 frontend with a hardware-specific C3 adapter and the original tested relay. A single-home reference implementation: Android/iOS Flutter application, cloud relay, local bridge, LAN gateway, and executable simulator. The Python backend was tested in the supplied environment; Flutter and ESP32 hardware were not available there. This is a production-oriented starting point, **not a certified or fully deployment-validated release**.

## Architecture

```mermaid
flowchart LR
  App[Flutter app] <-->|HTTPS / WSS over Wi-Fi or mobile data| Cloud[Cloud FastAPI relay]
  App <-->|HTTPS / WSS on LAN| Local[LAN FastAPI gateway]
  Connector[Python HomeConnector] <-->|Outbound WSS| Cloud
  Connector <-->|Loopback WS| Local
  Connector <-->|Existing callbacks| Server[Existing server.py / Whisper / TTS]
  Server <-->|Existing hardware protocol| ESP[ESP32-S3 hub]
  Server <-->|Wi-Fi HTTP| C3[ESP32-C3 balcony node]
  App <-->|Nordic UART BLE| ESP
```

No cloud-to-home inbound port forwarding is necessary. The app prefers a configured LAN endpoint at connection time and uses cloud if LAN cannot provide live state. When an established connection fails, it retries; resume or the refresh button re-probes LAN. While on cloud, the mobile client also probes the configured LAN gateway approximately every 30 seconds (when no appliance command is pending), and reconnects via LAN when live state is available. The LAN server URL is the **Python host / reverse proxy URL**, not the ESP32 IP displayed by BLE.

### Contents

- `mobile/`: Dart sources, dependency manifest, test, bootstrap for generated Android/iOS platform scaffolding.
- `backend/`: shared JSON models, relay, authentication, WS/HTTP endpoints.
- `connector/home_connector.py`: reconnecting async bridge; cloud and LAN supported concurrently.
- `connector/integration_example.py`: mount the gateway and create the connector for your own FastAPI app.
- `connector/example_server.py`: simulator (not actual ESP32 or Whisper processing).
- `Dockerfile`, `render.yaml`, `railway.json`, `Caddyfile.example`: deployment templates.
- `tests/`: Python contract and live local-process integration tests.

## 1. Run the Python system

Python 3.13 is the tested runtime. From the repository root:

```sh
python -m venv .venv
# Linux/macOS: source .venv/bin/activate
# Windows PowerShell: .venv\Scripts\Activate.ps1
python -m pip install -r requirements.txt
python -m pip install pytest httpx
python -m pytest -q
python -c "import secrets; print(secrets.token_urlsafe(48))"
```

Run the token command THREE times to create distinct `APP_TOKEN`, `HUB_TOKEN`, and `LAN_HUB_TOKEN`. Use the real generated values, not example strings. Set environment variables in your shell or secret manager. For PowerShell use `$env:APP_TOKEN = 'your-generated-value'` etc.; for Bash use `export APP_TOKEN='...'`. Use the same app token in the cloud and LAN gateway. Only the connector knows the hub tokens.

**Terminal A — cloud emulator** (for local smoke test only):

```sh
python -m uvicorn backend.main:app --host 127.0.0.1 --port 8000 --workers 1 --ws-max-size 3000000
```

**Terminal B — local simulator** (set all three tokens again in this shell):

```sh
# Bash:
export CLOUD_HUB_URL=ws://127.0.0.1:8000/ws/hub
# PowerShell equivalent: $env:CLOUD_HUB_URL = 'ws://127.0.0.1:8000/ws/hub'
python -m uvicorn connector.example_server:app --host 127.0.0.1 --port 8001 --workers 1 --ws-max-size 3000000
```

Verify `GET http://127.0.0.1:8000/state` with `Authorization: Bearer <APP_TOKEN>`; LAN equivalent is `http://127.0.0.1:8001/smarthome/state`. These loopback addresses are intentionally not mobile endpoint settings. Use trusted HTTPS via a reverse proxy for phone testing. The simulator starts all appliances off and voice returns an audible tone plus a simulation message; it does not actuate anything by voice.

## 2. Deploy relay

Push the repository to your own Git repository. On Railway or Render select Docker deployment, one replica, environment `HUB_ID=home_hub_01`, `HUB_TOKEN`, `APP_TOKEN`. Use the service's HTTPS hostname. Health endpoint `/healthz` indicates process liveness, not hub health; authenticated `/state` includes hub status. No secrets are included in the project. Do not use a service tier that sleeps if continuous availability is required. Platform manifests are templates and have not been deployed/tested. For a VPS use Docker plus a TLS reverse proxy, restrict direct access to the application port, and use an externally managed certificate. Set proxy timeouts > 70 seconds for voice and support WebSocket upgrades. Add rate limits, monitoring, memory limits and request timeouts at the proxy; do not enable public access to the LAN gateway.

The relay holds only latest telemetry and pending requests in memory. Run exactly one worker/replica per home. Restarts clear the relay state until the connector reconnects. Multi-home, durable command audit, user enrollment, token rotation without downtime and horizontal scaling need a real identity/data layer (e.g. OIDC + Redis/Postgres) and are not implemented.

## 3. Integrate existing server.py

**Recommended for the exact supplied hardware: see [HARDWARE_INTEGRATION.md](HARDWARE_INTEGRATION.md)** for the C3 adapter, real port 8000, callback signatures and pin map. The old generic bridge below also remains available if your existing server already owns all five devices. Use one bridge only, not both.



Copy `backend/` and `connector/` beside the existing server (or install the project modules in its Python environment). Use the real hardware code for the three callbacks; no assumption has been made about its existing API, GPIO transport, HTTP routes, or state cache. **Do not replace your existing server.py with the simulator.**

```python
from connector.integration_example import install_bridge

# app = your existing FastAPI instance
bridge = install_bridge(app, read_snapshot, apply_command, recognize_execute_speak)

# Add these calls to your existing application lifespan/startup/shutdown:
# await bridge.start()    # after hardware initializes
# await bridge.stop()     # before hardware shuts down

# Immediately after every CONFIRMED relay/voice/touch/sensor update:
# bridge.notify_changed()
```

If your `app` already has a lifespan, preserve it and insert the start/stop calls there. Do not register an independent second lifespan. Start `server.py` on its actual port and set `LAN_HUB_URL=ws://127.0.0.1:<actual-port>/smarthome/ws/hub`. Set `CLOUD_HUB_URL=wss://<cloud-host>/ws/hub`, `HUB_ID`, and the three tokens. Omitting the cloud URL enables LAN-only use. Keep the existing Python server routes on a trusted interface; mount `/smarthome` behind the proxy. Set the correct upstream port in the Caddy example. Do not proxy the original unauthenticated hardware routes to the public internet.

### Callback contracts

`async read_snapshot() -> dict`: return actual, thread-safe cached hardware readings (do not perform a blocking sensor scan). Connector adds `hub_id` and current `timestamp`. The schema is the one supplied by the user with optional `hub_ip` (ESP32 address), `wireless: true` for device2, and null values for unknown readings or actuator states. `status: offline` if the ESP hub is unavailable. Never invent `false` for an unreachable wireless node. Example:

```python
{
  'status': 'online', 'hub_ip': '192.168.1.100',
  'sensors': {
    'temperature': {'value': 26.5, 'unit': '°C'},
    'humidity': {'value': 62.0, 'unit': '%'},
    'gas': {'value': 140.0, 'unit': 'ppm', 'alert': False},
    'motion': {'detected': False}
  },
  'actuators': {
    'device1': {'name': 'Bedroom Light', 'type': 'light', 'state': True},
    'device2': {'name': 'Balcony Light', 'type': 'light', 'state': False, 'wireless': True},
    'device3': {'name': 'Kitchen Light', 'type': 'light', 'state': False},
    'device4': {'name': 'Bedroom Fan', 'type': 'fan', 'state': True},
    'device5': {'name': 'Living Room Light', 'type': 'light', 'state': False}
  }
}
```

`async apply_command(device_id, action) -> None`: dispatch to the existing ESP32-S3 or C3 transport; `turn_on` and `turn_off` are absolute, `toggle` must be atomic with respect to physical/voice operations. Return only when the hardware has acknowledged and the state cache reflects the confirmed state. Raise on timeout, unavailable device, or state mismatch. Keep command timeout under six seconds and ensure the underlying hardware I/O has a deadline and cannot execute an old request after its deadline. The adapter must share its hardware lock with existing voice/touch changes. The bridge serializes its own command callbacks only. For blocking hardware code use bounded worker threads with their own I/O deadlines; cancelling `asyncio.to_thread` does not stop the thread.

`async recognize_execute_speak(wav_bytes) -> (transcription: str, action: str, reply_wav: bytes)`: call the existing Faster-Whisper model, validate a supported intent, dispatch through the same confirmed actuation function, run pyttsx3 TTS to a unique temporary file (serialize engine access and convert to mono PCM16 WAV if the platform produces another format). Use a bounded executor for blocking recognition/TTS; clean up temporary files. Do not execute arbitrary text, shell commands, or unrecognized intents. Return a genuine action outcome, not a guessed success. Voice input is 16 kHz mono PCM16 WAV; output is mono PCM16 WAV at 8–48 kHz, max ~964 KB. Call `bridge.notify_changed()` when voice changes a device, before TTS completes if possible. The existing speech model and hardware adapter were not provided, so this binding is intentionally the user's responsibility.

### Mapping

| ID | Name | Hardware |
|---|---|---|
| device1 | Bedroom Light | S3 GPIO 2 relay |
| device2 | Balcony Light | C3 Wi-Fi HTTP |
| device3 | Kitchen Light | S3 GPIO 8 relay |
| device4 | Bedroom Fan | S3 GPIO 9 MOSFET |
| device5 | Living Room Light | S3 GPIO 10 relay |

DHT22 GPIO 1: temperature/humidity; MQ-2 GPIO 7: gas; PIR GPIO 18: motion. This repository does not modify the ESP firmware or GPIO wiring.

## 4. Build Flutter for Android/iOS

Install Flutter stable 3.32 or newer, Android Studio/SDK, and for iOS a Mac with Xcode and CocoaPods. `flutter doctor` should pass relevant checks. The platform scaffolds are intentionally generated from your installed Flutter SDK rather than shipping unverified Gradle/Xcode boilerplate. From repository root:

```sh
python mobile/bootstrap.py
cd mobile
flutter analyze
flutter test
flutter devices
flutter run
# Android release after signing setup:
flutter build apk --release
# iOS on macOS, configure your own signing team / bundle ID in Xcode:
flutter build ipa
```

Bootstrap generates platform projects, sets Internet/BLE/microphone/local network permissions, disables Android cleartext, configures minimum SDK and iOS keychain. On iOS, ensure Podfile and Xcode deployment target are at least 13, and enable Keychain Sharing for the app signing team. Verify permission_handler's iOS macros for any iOS permission calls you add; this source uses the recorder and CoreBluetooth native permission APIs on iOS. Review the generated files, choose your own application/bundle ID and signing keys, and commit the resulting platform files and `pubspec.lock` once validated. Review pinned plugin licenses (particularly flutter_blue_plus) before commercial redistribution; do not assume latest package licenses are identical. No APK or IPA is included.

Open Settings in the app. Enter cloud HTTPS URL (e.g. `https://your-relay.example.com`) and optional LAN HTTPS URL (e.g. `https://home.example.com/smarthome`) and the app token. To allow offline Internet-free local operation, set up local DNS and a trusted certificate on your LAN proxy; a publicly trusted cert obtained via DNS-01 is one option. Use the provided Caddy template. Never disable certificate checking or transmit the app token over LAN HTTP. Secure storage holds endpoint/token configuration and the last provisioned ESP32 IP; Wi-Fi password remains in firmware NVS rather than the phone's long-term storage.

BLE setup: turn on Bluetooth, grant requested permissions, scan and connect to SmartHome. It discovers the NUS service and both characteristics, subscribes to TX before writing `SCAN\n`. Select an SSID or enter one manually; type Wi-Fi password and submit. `Connected! IP: ...` switches to dashboard. The terminal has timestamps, TX/RX colors, auto-scroll, clear display, command entry, STATUS/SCAN/CLEAR/RESET/REBOOT shortcuts. Destructive commands require confirmation. It is functionally similar to a serial terminal, not a feature-for-feature clone of any proprietary app.

## 5. Protocol additions / compatibility

The supplied telemetry and command objects are unchanged in meaning, with optional `hub_ip` and nullable unavailable readings. WebSocket envelopes are new:

| Endpoint | Direction / payload |
|---|---|
| `/ws/hub` | hub sends `{"type":"telemetry","snapshot":{...}}` on change or every 10 s |
| `/ws/hub` | relay sends `{"type":"command","request_id":"...","expires_at":123,"command":{...}}` |
| `/ws/hub` | relay sends `{"type":"voice","request_id":"...","expires_at":123,"audio_wav_b64":"..."}` |
| `/ws/hub` | hub sends `{"type":"result","request_id":"...","ok":true}` or error; voice success includes `result` with transcription/action/audio |
| `/ws/app` | app sends `{"type":"command","command":{...}}` |
| `/ws/app` | relay sends telemetry envelope with `online`, `snapshot`, `epoch`, `revision`; sends `command_result` with original `command_id` and `ok` or `error` |
| `/ws/app` | app sends `{"type":"ping","id":"..."}`; relay responds `pong`, same id and `online` |
| `GET /state` | latest telemetry envelope (app token) |
| `POST /voice` | body `audio/wav`, app token; JSON `transcription`, `action`, `audio_wav_b64` |

LAN paths are prefixed with `/smarthome`. Both hub and app use Authorization Bearer headers; do not put tokens in URLs. Server time and home machine time must be synchronized (NTP) for command deadlines. Relay timeouts: command 12 s, voice 65 s. Audio recording cap 28 seconds in UI, 30 seconds on backend. The app never automatically replays a command after disconnect; it rolls back optimistic state to last confirmed data and marks outcome unknown. Duplicate ID protection lasts only for the latest 2048 IDs in a running connector; persistent exactly-once execution across restarts is not implemented. App sends explicit on/off, avoiding accidental duplicate toggles. The backend supports `toggle` for protocol clients.

BLE UUIDs and raw commands exactly match the supplied specification. The firmware scan output grammar was NOT provided. Parser supports lines `1. MyWifi, -55`, `MyWifi (RSSI: -55 dBm)`, and JSON lines `{"ssid":"MyWifi","rssi":-55}`. Manual SSID input is always available. BLE writes are chunked at ATT MTU minus 3; firmware must accumulate bytes until newline. If the firmware currently treats each write as a complete command, change it or negotiate a larger MTU and verify. Firmware must persist Wi-Fi credentials in NVS. The comma-separated wire format cannot represent SSIDs/passwords containing commas or newlines without a firmware protocol change. Logs redact Wi-Fi commands and known password strings, but the BLE link itself must be encrypted/authenticated by firmware to protect credentials; logging redaction is not a substitute. Require physical setup mode and authenticated LE Secure Connections / bonding, restrict dangerous commands, and disable provisioning outside a short setup window. The app does not claim that your current firmware enforces these protections.

## 6. Latency and safety

The 10-second telemetry interval is a heartbeat, **not the state-sync delay**. `notify_changed()` triggers immediate WebSocket fan-out. The callback must be wired to physical ESP events; polling every 10 seconds cannot satisfy the requested <200 ms. RTT shown in the app is phone-to-relay round trip, not ICMP ping of the ESP. Hub offline is detected from disconnection or missing validated telemetry after about 25 seconds; mobile checks every five seconds. Public cellular latency, firmware transport, OS background scheduling and connection changes can exceed 200 ms. No end-to-end latency guarantee is claimed. Benchmark p50/p95/p99 for touch/voice-to-screen under LAN and cellular before accepting the system.

Gas ppm is only meaningful after sensor calibration, proper heater warmup and gas-specific conversion; never label raw ADC values as ppm. Threshold UI: <1000 Clean, 1000–2000 Elevated (inclusive), >2000 or explicit alert Gas alert; null Unknown. MQ-2 and this dashboard are not certified fire/gas alarm systems. Use certified independent gas/smoke alarms. Do not rely on a phone alert for life safety. Use qualified electrical installation for mains relay circuits, correct isolation and DC fan driver protection. BLE setup and actuator control require local physical safeguards; the cloud is not a safety interlock.

## 7. Release checklist

- Python tests: authentication and role separation, online/offline, five-device snapshots, actual relay/connector process tests, command acknowledgement, LAN/cloud synchronization, repeated command IDs, WAV validation and simulator voice playback response.
- Flutter test and analyzer, real Android BLE and recording, real iOS BLE/recording/signing, permission denial paths, screen sizes and accessibility.
- Capture actual firmware SCAN reply and fragmentation; verify provisioning persistence, password handling, pairing/security, reboot/reset behavior.
- Bind and test all hardware callbacks; unplug C3 and S3 individually, verify unknown/offline handling. Confirm physical touch and existing room voice both trigger `notify_changed()`.
- Test LAN without internet, cellular cloud, Wi-Fi/mobile transitions, relay restart, local restart, duplicate and expired commands, concurrent voice/physical/app commands.
- Record latency distribution from physical change through actual UI rendering; ensure clocks synchronized.
- Set up TLS, private LAN DNS, secret rotation, external rate limits, monitoring, abuse protection, crash/error logging without credentials or audio. Pin resolved Flutter dependencies and perform dependency/security review.

The provided GitHub Actions workflow is an unexecuted template that runs Python tests, generates Flutter scaffolding, analyzes Dart, runs tests and builds a debug APK. iOS builds need macOS signing/CI setup. Voice recordings pass through the cloud in remote mode, are not intentionally persisted by this relay, and should not be captured in proxy logs. This system is scoped to a trusted single household.

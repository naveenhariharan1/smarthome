# SmartHome v1.2 | Integration with your built hardware

## What stays unchanged

The existing ESP32 firmware, electrical connections and local voice pipeline remain intact. The app is not a replacement for the S3 firmware. The local server remains the authoritative controller; the cloud is a relay. BLE is for setup/diagnostics, not the normal appliance control transport.

| Device | Physical mapping | Connector route |
|---|---|---|
| device1 | Bedroom Light, S3 GPIO 2 | existing S3 command callback |
| device2 | Balcony Light, C3, balconylight.local | HTTP /balcony/on or /balcony/off, /status readback |
| device3 | Kitchen Light, S3 GPIO 8 | existing S3 command callback |
| device4 | Bedroom Fan, S3 GPIO 9, 12V D4184 | existing S3 command callback |
| device5 | Living Room Light, S3 GPIO 10 | existing S3 command callback |
| temperature / humidity | DHT22 GPIO 1 | existing S3 telemetry cache |
| gas | MQ-2 GPIO 7 | existing calibrated ppm telemetry cache |
| motion | PIR GPIO 18 | existing S3 telemetry cache |

The S3 microphone GPIO 4 (16 kHz), I2S output GPIO 15/16/17 and ILI9341 SPI TFT pins 11/12/13/14/21/47/48 are unchanged. GPIO 5 and 6 remain unused. No firmware writes or GPIO operations are performed by this Python package.

## Add the bridge to server.py

Copy `backend/` and `connector/` next to your server. Install the pinned dependencies in a compatible environment after checking your existing Whisper dependencies; do not blindly replace a working environment. Set `APP_TOKEN`, `HUB_TOKEN`, `LAN_HUB_TOKEN` (three independent random tokens), `HUB_ID=home_hub_01`, `LAN_HUB_URL=ws://127.0.0.1:8000/smarthome/ws/hub`, `CLOUD_HUB_URL=wss://YOUR-RELAY/ws/hub` in your environment. Omit the cloud URL for LAN-only mode. Keep one Uvicorn worker. The Python server remains on port 8000.

```python
from connector.hardware_adapter import BalconyNode, install_hardware_bridge

# Define these three async functions using YOUR existing server implementation:
# read_s3_snapshot() -> dict
# apply_s3_command(device_id, action) -> None
# recognize_execute_speak(wav_bytes) -> (transcription, action, reply_wav_bytes)

# Existing FastAPI app instance; do not create a duplicate application.
bridge = install_hardware_bridge(
    app, read_s3_snapshot, apply_s3_command, recognize_execute_speak,
    balcony=BalconyNode(base='http://balconylight.local',
                        command_method='GET', state_path='state'),
)

# In the EXISTING lifespan, after the hardware is ready:
# await bridge.start()
# In its shutdown/finally block, before closing hardware:
# await bridge.stop()

# In the existing event handler, after every confirmed state change:
# bridge.notify_changed()
```

The above names are integration hooks, not functions presumed to exist in your server. The actual server.py and S3 command/event protocol were not supplied. Bind them to existing functions; do not paste undefined names and expect hardware control.

- `read_s3_snapshot`: return the given telemetry schema (hub_id/timestamp optional; C3 may be absent), including canonical names and types, actual cached values, online/offline status and optional `hub_ip`. Use null for unknown sensor/device states. Return quickly; do not read DHT directly on every request. Mark stale S3 data offline. The adapter validates data and publishes unknown/offline on malformed or unavailable snapshots.
- `apply_s3_command`: accept device1,3,4,5 and explicit `turn_on`/`turn_off`. Send through the existing S3 link and wait for actual S3 acknowledgement and cache update. Raise on failure. The adapter checks the confirmed state against the desired state. Do not claim success from a successful write alone.
- `recognize_execute_speak`: call your existing faster-whisper small.en/int8/8-thread model (reuse model, no reloading), your validated intent parser, confirmed actuator handler, and cached TTS. Return `(text, action_description, actual_reply_wav_bytes)`. The input is 16 kHz mono PCM16 WAV. Output mono PCM16 WAV, 8–48 kHz, maximum ~964 KB. Use the same hardware lock/dispatcher for room voice and app commands; do not run an independent GPIO writer. For C3, use the existing dispatcher's confirmed status or the adapter's `await bridge.actuate('device2','turn_on')` within your shared lock and refresh the C3 cache. Publish the change before TTS when possible. Blocking Whisper/HTTP/TTS operations should not block the event loop; bounded worker pool and hardware timeouts are necessary.

## C3 status contract (verify before live use)

The endpoint paths are specified, but HTTP methods and response format are not. Default assumptions: GET commands and GET /status returning `{"state": true}` or `{"state": "on"}`. Change `command_method` to POST or PUT if required; change `state_path` to e.g. `relay.on` for `{"relay":{"on":true}}`. If firmware returns a non-JSON status, implement a parser in BalconyNode._read. The adapter does not pretend a failed request means OFF. It marks device2 unknown on network failures, and never automatically repeats a command whose outcome is uncertain. mDNS must resolve from the server machine; use a DHCP-reserved LAN IP if needed. Plain HTTP C3 traffic stays inside the trusted LAN; no public forwarding of C3 routes.

The C3 status polling runs independently every ~1 second after each poll (plus request duration). Commands issued by the bridge confirm readback immediately, but changes performed outside it may take longer than 200 ms. For faster external C3 changes, wire an event from the existing dispatcher or add a firmware push event and update the cache immediately. S3 callbacks trigger event-driven publication; the 10-second heartbeat is only for liveness.

## Production checks before energizing loads

- Confirm the MQ-2 module analog output never exceeds the ESP32-S3 ADC pin's permissible input voltage; a 5 V powered analog module may require scaling. Verify the relay/MOSFET signal levels and actual active polarity, flyback protection for inductive loads, and current ratings. These are verification points, not claims that your wiring is incorrect. Use qualified electrical installation and independent certified smoke/gas alarms. Raw ADC counts are not ppm.
- Confirm BLE authenticated encryption/bonding and a physical provisioning window before sending Wi-Fi passwords. Firmware needs to accumulate fragmented NUS commands until newline. Verify the actual scan response grammar and RESET/HELP support (the new spec does not list those commands). Unknown BLE commands should be rejected by firmware.
- The frontend differentiates BLE, hub, and unavailable individual actuator states. Gas alerts in app are foreground monitoring only, not a guaranteed background safety notification. No automatic fan/relay actuation on gas warning is added.
- LAN proxy requires a trusted HTTPS certificate and local DNS. Cloud uses WSS with separate hub/app tokens. Do not expose the original port 8000 or existing unauthenticated hardware routes to the internet. Caddy example now targets real port 8000; for the simulator, change to port 8001.
- Run physical integration tests on all five devices, verify startup safe states and manually change a relay from the TFT/room voice. Measure physical-to-app latency over LAN and cellular. Test unknown C3 status, loss of S3, cloud outages, voice WAV playback, BLE pairing, iOS and Android permissions. A release APK/IPA is not included; Flutter and real hardware were unavailable during generation.

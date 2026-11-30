# Edge-AI v2.0 — installation and integration

## What is new

The original Flutter application, LAN/cloud relay and BLE protocol are preserved. `edge_ai/` adds a typed function-calling planner, a conservative offline planner, local Faster-Whisper STT, cached normalized local TTS, a shared voice pipeline, and an installer for the existing FastAPI application. S3 actuation is serialized; C3 HTTP runs independently and can execute concurrently with wired actuation. Every successful result requires confirmation from the hardware adapter. The app displays the hub's voice phase and reported firmware version; remembered BLE reconnection is attempted while the app is running. A remembered BLE ID is not cryptographic authentication.

## Install and run a simulator

Use a Python version supported by Faster-Whisper and its binary dependencies (Python 3.11 or 3.12 recommended for real STT; the relay and unit tests were run on 3.13). Install eSpeak NG/eSpeak and make its executable available on PATH, or set `TTS_EXECUTABLE` to its absolute path. On the machine with the existing TTS engine, inject your async TTS callback instead. The voice model needs a first-time download or a pre-downloaded local model; it is not included in the archive.

```bash
python -m venv .venv
# Activate the virtual environment for your OS.
python -m pip install -r requirements-edge.txt
python -m pip install pytest
python -m pytest -q
```

Create three distinct secure tokens using `python -c "import secrets; print(secrets.token_urlsafe(48))"`. See `.env.example` for all environment variables. Set them in your shell or process manager (the project does not automatically load .env files). To run the explicitly simulated Edge-AI server on the home machine:

```bash
export SMART_HOME_SIMULATOR=1
export LAN_HUB_URL=ws://127.0.0.1:8000/smarthome/ws/hub
python -m uvicorn server:app --host 127.0.0.1 --port 8000 --workers 1 --ws-max-size 3000000
```

On Windows PowerShell use `$env:SMART_HOME_SIMULATOR='1'` and `$env:LAN_HUB_URL='ws://127.0.0.1:8000/smarthome/ws/hub'`. The simulator controls only in-memory states, including a mocked C3. To avoid confusion, do not use the simulator alongside a real home configuration. For a no-STT network smoke test, the earlier `connector.example_server` remains available. Flutter's local demo mode does not require a Python service.

## Real server.py integration — keep your existing working hardware code

Copy `edge_ai/`, `connector/`, and `backend/` alongside your existing server. Do not overwrite your server.py with the simulator. Mount the gateway once, before startup. Adapt the following to the existing FastAPI app and lifecycle:

```python
from edge_ai.integration import install_edge_system

system = install_edge_system(
    app,
    read_s3_snapshot,      # async function returning actual cached S3 telemetry
    apply_s3_command,      # async function sending confirmed wired commands
    # stt=your_async_stt,  # optional; default is Faster-Whisper small.en
    # tts=your_async_tts,  # optional; default is normalized cached eSpeak
)

# Add to EXISTING lifespan startup, after hardware initialization:
# await system.start()
# Add to EXISTING lifespan shutdown, before hardware teardown:
# await system.stop()

# On actual sensor, TFT/physical or actuator state changes:
# system.notify_changed()

# On VAD state transitions from existing firmware, if reported:
# system.set_voice_state('listening')  # or 'recording', 'idle', etc.

# Inside your EXISTING room-microphone upload route:
# text, action, reply_wav = await system.voice(raw_pcm16_wav)
# Return reply_wav using the format your existing ESP32 already expects.
```

`read_s3_snapshot()` must mark status offline when the S3 stops responding, report only recent measured values (null when unknown), include all five device metadata entries per the documented schema (device2 may have null state, since C3 status is supplied separately), and optionally return `hub_ip` and `firmware_version`. `apply_s3_command(device, action)` must return only after the authoritative S3 state cache reflects the change. Never invent an ACK or use a desired state as a measured state. All server-side room voice actions should flow through `system.voice` or the same `system.hardware.actuate` adapter rather than independently issuing GPIO or HTTP commands. The local server must still consume physical state events from its existing firmware transport. If the firmware only polls, the under-200-ms target cannot be guaranteed. The C3 status path and method must match its actual firmware. `C3_BASE_URL` is a trusted fixed LAN endpoint; mDNS resolution may require OS configuration or a reserved LAN IP.

Room microphone WAV and mobile microphone WAV use 16 kHz mono PCM16. The default reply is normalized 16 kHz mono PCM16 WAV. Existing ESP32 audio framing or raw PCM requirements must be mapped by the original room upload route. The reported speaking state reflects reply synthesis, not confirmed completion of playback; firmware playback events can update the state independently.

## LLM configuration and safety boundary

By default the offline `RulePlanner` handles explicit English commands; no external LLM is contacted. To use a tool-capable OpenAI-compatible local or hosted model, set `LLM_BASE_URL` (including `/v1` if required), `LLM_MODEL`, and optionally `LLM_API_KEY`. The provider must support Chat Completions `tools` and `tool_calls`. Use HTTPS for hosted models; use loopback/local trusted endpoints for local models. Hosted models receive the transcript (not raw WAV or tokens for the hardware). The supplied LLM transport is mocked in automated tests; a real model/provider has not been tested. The user did not provide a model/provider or the remainder of the LLM specification.

Only two functions exist: `set_devices(devices, action)` with fixed IDs and explicit on/off; `read_status(scope)` with fixed read-only query categories. The entire plan is validated before execution. Any physical action must also match the independent conservative offline grammar exactly. This deliberately limits conversational flexibility: mixed on/off requests, implicit routines like “I'm leaving home”, aliases from the phone, schedules, and open-ended conversation do not actuate devices. Use a direct explicit command. Model-generated prose is never used to report success. Partial failure is reported per appliance; no automatic replay. Room speech recognition is not identity authentication; physical access or an external authenticated voice policy is required. Remote app access uses the existing app token; there is no multi-user permission system.

Supported examples:

- Turn on the bedroom light.
- Turn off all the lights. (fan unchanged)
- Turn everything off.
- Turn on the balcony light and bedroom fan.
- What is the room temperature?
- What is the humidity?
- Is there any gas detected?
- Is someone moving in the room?
- Which appliances are running?
- Is the balcony light connected? (returns last currently reported C3 state or unknown)

## Mobile and cloud

Follow README.md for Flutter bootstrap and native permissions, and cloud deployment. Set the LAN app URL to the trusted HTTPS reverse proxy for the Python host (including `/smarthome`), and cloud app URL to the deployed relay HTTPS hostname. BLE-provisioned ESP32 IP is not the Python host URL. BLE provisioning currently uses the original ASCII protocol; Wi-Fi credentials require encrypted/authenticated firmware characteristics for real confidentiality. Do not send credentials on a public/untrusted BLE connection. Background BLE reconnect and push notifications are not included; gas haptics are foreground-only. The included HTML/PNG preview is the earlier design prototype, not a live v2 client.

## Release gates

- Run `flutter analyze`, `flutter test`, `flutter run` on real Android and iOS; Flutter was unavailable in the test environment. Platform scaffolds are generated by `mobile/bootstrap.py`.
- Test actual BLE scan response formatting, fragmentation, firmware command confirmation and encrypted pairing on both platforms. A remembered BLE identifier alone does not prove device identity.
- Integrate and test original S3 telemetry/control transport and room audio framing. C3 command method and JSON field are configurable and require physical verification.
- Test real Faster-Whisper decoding and live chosen LLM. The tests use mocked STT/model output; actual eSpeak synthesis was tested locally.
- Measure local and remote latency, command concurrency and reconnection. C3 external changes are polled (1 second default); <200 ms for independently changed C3 state is not guaranteed without C3 events.
- Validate token deployment, TLS, proxy rate limits, restart recovery, and device authorization. Relay remains single-home/single-process/in-memory; command deduplication is not persistent across restarts.
- Use a certified smoke/gas alarm. MQ-2 ppm requires calibration; do not infer safety from the display. Verify 5V sensor outputs (especially MQ-2 analog and PIR output) are within ESP32 input voltage limits using suitable level shifting or division, and verify power/current and relay isolation. This is not a hardware safety certification.

# SmartHome v3.2 — Backend & LLM development

The v3.1 Studio mobile frontend is unchanged. This release adds the authenticated text assistant API, a development CLI, a safe read-only LLM preflight, explicit mixed on/off requests, stricter model URL validation and a simulator with unavailable sensors by default. Voice and text share the same validated action and local TTS path. No hardware firmware or original `server.py` is included or replaced. The included `server.py` is strictly a simulator.

## Windows quick start (simulated hardware)

Install Python 3.11/3.12 and eSpeak NG (on PATH, or set `TTS_EXECUTABLE` to the executable path). Use a PowerShell terminal in this extracted project.

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements-edge.txt pytest
.\.venv\Scripts\python.exe -m pytest -q
$env:APP_TOKEN = (python -c "import secrets; print(secrets.token_urlsafe(48))")
$env:LAN_HUB_TOKEN = (python -c "import secrets; print(secrets.token_urlsafe(48))")
$env:HUB_TOKEN = (python -c "import secrets; print(secrets.token_urlsafe(48))")
$env:SMART_HOME_SIMULATOR = '1'
$env:LAN_HUB_URL = 'ws://127.0.0.1:8000/smarthome/ws/hub'
# Use offline grammar until you intentionally configure a model:
Remove-Item Env:LLM_BASE_URL -ErrorAction SilentlyContinue
.\.venv\Scripts\python.exe -m uvicorn server:app --host 127.0.0.1 --port 8000 --workers 1 --ws-max-size 3000000
```

Keep the server terminal running. Open a second terminal in the same project and set `$env:APP_TOKEN` to the identical token from the server terminal (retrieve via `echo $env:APP_TOKEN` before starting, keep private). Run:

```powershell
.\.venv\Scripts\python.exe -m edge_ai.assistant_cli "What is the room temperature?"
.\.venv\Scripts\python.exe -m edge_ai.assistant_cli "Turn on bedroom light and balcony light" --audio reply.wav
.\.venv\Scripts\python.exe -m edge_ai.assistant_cli "Turn off all the lights"
```

Or omit text for interactive mode. The simulator reports unavailable sensors by default. Set `SIMULATOR_SENSORS=1` before startup for synthetic sensor data. No physical devices are contacted. The CLI supports local loopback and trusted HTTPS cloud endpoint URLs via `--url`.

## Local LLM (optional; not included in archive)

Install Ollama from https://ollama.com/download. A starting model candidate is `qwen3:4b` (model weights approximately 2.5 GB; actual RAM use is higher and depends on context). Use a larger tool-capable model if hardware allows. Tool-call accuracy and latency must be measured on your machine. Start Ollama, download the model, and configure the same terminal that will launch the backend:

```powershell
ollama pull qwen3:4b
$env:LLM_BASE_URL = 'http://127.0.0.1:11434/v1'
$env:LLM_MODEL = 'qwen3:4b'
.\.venv\Scripts\python.exe -m edge_ai.check_llm
```

A passing preflight means the model returned the expected read-only function call; it does not certify general model accuracy. Stop and restart the backend with the same token configuration. Hosted OpenAI-compatible endpoints require HTTPS and optionally `LLM_API_KEY`; transcripts may leave the house. No key is embedded in the app. Invalid, conflicting, ambiguous or overbroad actuation plans are rejected before side effects. The strict grammar must agree with the model's physical intent; explicit mixed actions are now supported when joined by “and” with repeated turn/switch verbs. Sequenced actions, routines, schedules, arbitrary aliases and open-ended conversation are not implemented. Commands with a question mark do not actuate via the offline parser. When the LLM is enabled and unavailable, the system rejects commands rather than silently falling back; remove the model URL and restart to intentionally use offline mode.

## API contract (same on cloud and local gateway)

| Path | Method | Purpose |
| --- | --- | --- |
| `/healthz` | GET | Relay liveness |
| `/state` | GET | Authenticated current state |
| `/assistant` | POST | Authenticated JSON text command (max 1000 chars) |
| `/voice` | POST | Authenticated mono 16-bit 16 kHz WAV |
| `/ws/app` | WebSocket | Authenticated commands and live state |
| `/ws/hub` | WebSocket | Authenticated home connector |

Local gateway uses `/smarthome` prefix; relay uses root. Use `Authorization: Bearer <APP_TOKEN>` for app routes and distinct hub credentials for hub WebSocket. `/assistant` accepts `{"text":"Turn off all the lights"}` and returns the same response fields as voice: `transcription`, `action`, `audio_wav_b64`. Text route is for CLI/API clients; the existing Flutter app continues to use `/voice` and existing WebSockets. The UI has not been modified to expose text input. Audio replies may be silent if TTS fails, with an explicit action message. Never retry automatically when the outcome is unknown.

## Real home deployment

Read `EDGE_AI_INTEGRATION.md` and `HARDWARE_INTEGRATION.md`. Integrate the existing real S3 callbacks; do not run the simulator as the real server. The new text endpoint is mounted automatically by `install_edge_system`. Retain real event-driven S3 updates, actual state verification, null disconnected readings, and C3 status confirmation. Deploy the relay over HTTPS/WSS as in README. Use the premium app's advanced connection settings. Real S3 firmware protocol, model weights, installed native Flutter/Android SDK and cloud credentials are not provided. Actual model inference, real Whisper recognition, physical switching, native APK compilation and background alerts remain unverified. <200 ms sync is a target, not a guarantee. C3 external state polling remains one second. No certified safety alarm functionality is claimed.

The backend tests exercise real loopback HTTP/WebSockets and local eSpeak, with simulated devices and mocked LLM/STT. They do not connect to a real house or external model.

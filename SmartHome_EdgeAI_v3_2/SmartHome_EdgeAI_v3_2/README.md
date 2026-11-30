# v3.2 backend update

Start with [BACKEND_V3_2.md](BACKEND_V3_2.md). The Studio frontend is unchanged; the simulator now starts with unavailable sensors. Text assistant API and LLM preflight are added.

# Studio v3.1 frontend update

See [DESIGN_STUDIO.md](DESIGN_STUDIO.md) for the new design and motion details. The following v3.0 integration instructions remain applicable.

# SmartHome v3.0 — Porcelain / Bento + Edge-AI build package

This archive combines the redesigned v3.0 Porcelain Flutter UI with the v2.0 local Edge-AI engine and cloud relay. It is **source code, not a compiled APK**. The Android build workflow and scripts are provided, but native compilation, signing and real hardware integration have not been verified. No hardware firmware or original home server is replaced. Never overwrite your existing `server.py` with the supplied simulator.

## 1. Build an installable test APK

### Windows (local build)

Install Flutter stable (CI targets 3.32.8), Android Studio with Android SDK/API 35 and platform tools, JDK 17, and Python 3.12. Add Flutter and Python to PATH. Run `flutter doctor` and resolve Android toolchain issues; accept Android SDK licenses with `flutter doctor --android-licenses`.

In PowerShell, open this extracted project root:

```powershell
powershell -ExecutionPolicy Bypass -File .\build_android.ps1
```

The script generates the Android scaffolding, installs bundled icon/splash resources, fetches dependencies, runs analysis and tests, and builds `dist/SmartHome-test.apk`. If a step fails, it stops rather than claiming an APK was produced. On Linux/macOS, run `bash build_android.sh` with the same prerequisites. You can also run these commands manually:

```sh
python mobile/bootstrap.py --android-only
cd mobile
flutter analyze --no-fatal-infos --no-fatal-warnings
flutter test
flutter build apk --debug
```

Output: `mobile/build/app/outputs/flutter-apk/app-debug.apk`.

### GitHub Actions (no local Android toolchain required)

Create a private GitHub repository. Commit and push this extracted folder's **contents**, including hidden `.github/workflows/android-apk.yml`, to its `main` branch. Do not commit tokens, `.env`, key stores, or your existing private firmware unless intended. Enable Actions in the repository. Under Actions, select **Build SmartHome Android APK**, run the workflow if it has not already started, and open its successful run. Download `SmartHome-Android-test-apk` from Artifacts and extract `app-debug.apk`. This requires an account with Actions enabled and enough runner quota. The workflow has not been executed in this environment.

The output is a debug-signed, sideloadable test APK, not a production-signed release. Install it on your own trusted Android phone via `adb install -r app-debug.apk` (USB debugging) or transfer the file and use Android's per-source install permission. Never disable Play Protect or bypass unrelated security warnings. Production distribution requires your own private signing key and verified release build; the generated template application ID is `com.example.smarthome` and must be replaced before publishing. iOS requires a separate macOS/Xcode build and Apple signing. Do not share signing keys.

## 2. Try without hardware

Open the installed app, go to Settings and enable Interactive demo. The browser-only `preview/preview.html` also works offline. Demo starts with the environmental sensors unavailable. No live home commands should be sent while in demo mode. The app is live-mode by default and needs connection configuration to operate real appliances.

## 3. Run the local backend (home computer)

Python 3.11 or 3.12 is recommended for Faster-Whisper. Install eSpeak NG (or use your existing TTS callback); set `TTS_EXECUTABLE` to its full path if it is not in PATH. The first voice request may require downloading the Whisper model. From the extracted project root on Windows:

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements-edge.txt pytest
.\.venv\Scripts\python.exe -m pytest -q
```

Generate three different random tokens (run the following command three times; store them securely):

```powershell
python -c "import secrets; print(secrets.token_urlsafe(48))"
```

Set these environment variables in the same PowerShell window, replacing the placeholders with your actual distinct tokens:

```powershell
$env:APP_TOKEN = 'YOUR_APP_TOKEN'
$env:LAN_HUB_TOKEN = 'YOUR_LAN_HUB_TOKEN'
$env:HUB_TOKEN = 'YOUR_CLOUD_HUB_TOKEN'
$env:SMART_HOME_SIMULATOR = '1'
$env:LAN_HUB_URL = 'ws://127.0.0.1:8000/smarthome/ws/hub'
.\.venv\Scripts\python.exe -m uvicorn server:app --host 127.0.0.1 --port 8000 --workers 1 --ws-max-size 3000000
```

This is an **explicit simulator**; it does not control your physical house. To use it with the app, expose only `/smarthome/*` on a trusted HTTPS LAN reverse proxy (see `Caddyfile.example`) or through a deployed HTTPS cloud relay (below). The Flutter app rejects plain HTTP and untrusted TLS certificates. Use a certificate trusted by Android; do not bypass validation. A LAN hub URL is the address of the Python gateway, not the ESP32 BLE-reported address.

For the actual home, integrate `edge_ai.integration.install_edge_system` into your existing FastAPI `server.py`, supply your real S3 read/write callbacks, and call its startup/shutdown and physical event hooks. See `EDGE_AI_INTEGRATION.md` and `HARDWARE_INTEGRATION.md`. The original server and S3/C3 firmware source were not supplied, so the adapter cannot yet be confirmed against actual hardware. Report disconnected DHT/MQ-2/PIR measurements as null, not zero. C3 method and state field are configurable.

## 4. Enable the LLM

The offline rule engine is the default; it is not an LLM. To enable a real tool-capable model, run an OpenAI-compatible inference server (for example, a local Ollama server with a tool-capable model) on the home computer. Set these **before starting** the Python server:

```powershell
$env:LLM_BASE_URL = 'http://127.0.0.1:11434/v1'
$env:LLM_MODEL = 'YOUR_INSTALLED_TOOL_CAPABLE_MODEL'
# For a hosted model only, set a trusted HTTPS endpoint and its API key:
# $env:LLM_API_KEY = 'YOUR_PROVIDER_KEY'
```

No model weights or keys are included. Local provider must already be running, and its selected model must support Chat Completions `tools` / `tool_calls`. Hosted providers receive the transcribed text. Keys stay on the backend; never embed them in the APK. LLM commands are checked against a conservative independent grammar before physical actuation. Real provider and real Whisper inference still need testing; prior tests used mocks for those components.

## 5. Remote access over 4G/5G

Deploy the root `Dockerfile` on Render, Railway or a VPS. The provided `render.yaml` / `railway.json` describe the relay. Use a single worker/replica and HTTPS. Set `HUB_ID=home_hub_01`, `HUB_TOKEN`, `APP_TOKEN` in the hosting service. These must match the home connector. On the home computer, set:

```powershell
$env:CLOUD_HUB_URL = 'wss://YOUR-RELAY-HOST/ws/hub'
```

Restart the home backend. In the app, Settings > Connection configuration, enter your deployed `https://YOUR-RELAY-HOST`, the trusted local `https://YOUR-LAN-HOST/smarthome` if available, and the APP_TOKEN. Save & connect. LAN is preferred, cloud is the fallback. No public home IP or port forwarding required. The relay is not deployed by this package; hosting setup is needed.

## 6. What is verified, and what is not

- Python communication/LLM validation tests were rerun in this environment: see `TEST-RESULTS.txt`.
- The v3.0 browser preview was exercised with Chromium; see FRONTEND-TEST-RESULTS.txt. Native Flutter builds and widget tests have not been executed here; Android SDK/Flutter absent and downloads blocked.
- CI and local build scripts are included but not executed against a real Flutter toolchain. The generated Android APK will only exist if those builds succeed.
- Real S3/C3 communications, BLE encrypted provisioning, Whisper model inference, actual LLM provider, hosted relay, latency and release signing are pending verification.
- Safety alerts are foreground/session based. Persistent alert history and background push alerts are not implemented. MQ-2 is not a certified fire/gas alarm.

Other guides: `FRONTEND.md`, `ARCHITECTURE.md`, `EDGE_AI_INTEGRATION.md`, `HARDWARE_INTEGRATION.md` describe the earlier components; this README supersedes their build instructions where they differ.

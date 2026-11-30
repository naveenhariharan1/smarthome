# SmartHome v4.0 — Home Server Integration

Dual-MCU Edge-AI SmartHome system integrating local voice/AI (`Faster-Whisper` + Groq-first / LM Studio fallback), ESP32-S3 (`WS /ws/mcu`), ESP32-C3 wireless node (`balconylight.local`), local `/smarthome` mobile API, and outbound WSS connection to `wss://smarthome-relay.onrender.com/ws/hub`.

## Quick Start (Windows)

1. Copy `.env.example` to `.env` and fill in your private tokens (`HUB_TOKEN` matching Render, `APP_TOKEN`, `MCU_TOKEN`, `BALCONY_TOKEN`, `GROQ_API_KEY`).
2. Install Python dependencies:
   ```powershell
   pip install -r requirements.txt
   ```
3. Run automated tests:
   ```powershell
   python -m pytest tests/test_v4_integration.py -v
   ```
4. Start the home server:
   ```powershell
   python server.py
   ```

## Firmware Flashing

- **ESP32-S3** (`smarthome.ino`, `PartitionScheme=huge_app`):
  ```powershell
  arduino-cli compile --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi,PartitionScheme=huge_app smarthome.ino
  ```
- **ESP32-C3** (`porch_light_c3/porch_light_c3.ino`):
  ```powershell
  arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc porch_light_c3/porch_light_c3.ino
  ```
  Both sketches read `MCU_TOKEN_SECRET` / `BALCONY_TOKEN_SECRET` from gitignored `mcu_secrets.h`.

## Local Mobile API (`/smarthome`, `Bearer APP_TOKEN`)

- `GET /smarthome/healthz` (no auth)
- `GET /smarthome/state`
- `POST /smarthome/voice` (`audio/wav`, 16 kHz mono PCM16, 1–30s)
- `POST /smarthome/assistant` (`{"text": "..."}`)
- `WS /smarthome/ws/app`

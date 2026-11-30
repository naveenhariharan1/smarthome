# SmartHome v4.0 Home Server Integration Report

## Modified & Created Files
- **Created modules:** `protocol.py`, `state_manager.py`, `hardware_controller.py`, `mcu_gateway.py`, `cloud_connector.py`, `local_app_gateway.py`, `assistant_engine.py`, `tests/test_v4_integration.py`, `.env.example`, `requirements.txt`, `README.md`, `INTEGRATION_REPORT.md`
- **Modified:** `server.py`, `smarthome.ino`, `porch_light_c3/porch_light_c3.ino`, `.gitignore`
- **Git branch:** `feat/v4-home-integration`

## Verification Boundary
- **Simulated / Mocked (Passed):** 6/6 tests in `tests/test_v4_integration.py` (strict schema & staleness, action validator, all 5 devices + dedup + expiry + toggle-unknown + S3/C3 failures, offline/Groq fallback, `/smarthome` + `/ws/mcu` + `/ws/app` auth & sync, `CloudConnector` against local mock `backend/relay.py`).
- **Live Render Relay (`https://smarthome-relay.onrender.com/healthz`):** Checked only if `HUB_TOKEN` in `.env` matches Render; never connect a mock hub to production.
- **Physical Hardware:** Requires same 2.4 GHz Wi-Fi network for PC, ESP32-S3, and ESP32-C3 (`balconylight.local`), plus matching `HUB_TOKEN` from Render in `.env`.

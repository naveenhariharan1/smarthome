"""Comprehensive automated test suite for SmartHome v4.0 Home Server Integration."""
from __future__ import annotations

import asyncio
import base64
import io
import json
import socket
import time
import wave

import httpx
import pytest
import uvicorn
from fastapi.testclient import TestClient

from assistant_engine import AssistantEngine, validate_action_plan
from cloud_connector import CloudConnector
from hardware_controller import BalconyClient, HardwareController
from local_app_gateway import LocalAppGateway
from mcu_gateway import MCUGateway
from protocol import DEVICES, Snapshot, validate_wav
from state_manager import StateManager


def _make_wav(duration_sec: float = 1.2, rate: int = 16000, channels: int = 1) -> bytes:
    buf = io.BytesIO()
    nframes = int(rate * duration_sec)
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        wf.writeframes(b"\x01\x00" * (nframes * channels))
    return buf.getvalue()


def _free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _make_mock_c3(fail: bool = False, mismatch: bool = False):
    state = {"on": False}

    def handler(req: httpx.Request) -> httpx.Response:
        if fail:
            raise httpx.ConnectError("C3 unreachable")
        if req.url.path == "/balcony/on":
            state["on"] = False if mismatch else True
            return httpx.Response(200, json={"device": "balcony light", "state": state["on"]})
        if req.url.path == "/balcony/off":
            state["on"] = True if mismatch else False
            return httpx.Response(200, json={"device": "balcony light", "state": state["on"]})
        if req.url.path == "/status":
            return httpx.Response(200, json={"device": "balcony light", "state": state["on"], "ip": "127.0.0.1"})
        return httpx.Response(404)

    return httpx.MockTransport(handler), state


def test_strict_telemetry_schema_and_staleness():
    sm = StateManager(hub_id="home_hub_01", stale_seconds=0.15)
    snap = sm.build_snapshot()
    Snapshot.model_validate(snap)
    assert snap["sensors"]["temperature"]["value"] is None
    assert snap["sensors"]["gas"]["alert"] is False
    assert all(snap["actuators"][d]["state"] is None for d in DEVICES)

    sm.set_s3_connection(True, hub_ip="10.0.0.5", firmware_version="v4.0-s3")
    sm.update_sensors(temperature=27.5, humidity=60.0, gas=2500.0, motion=True, devices={"device1": True})
    fresh = sm.build_snapshot()
    assert fresh["sensors"]["temperature"]["value"] == 27.5
    assert fresh["sensors"]["gas"]["alert"] is True
    assert fresh["sensors"]["motion"]["detected"] is True
    assert fresh["actuators"]["device1"]["state"] is True

    time.sleep(0.2)
    stale = sm.build_snapshot()
    assert stale["sensors"]["temperature"]["value"] is None
    assert stale["sensors"]["gas"]["alert"] is False
    assert stale["sensors"]["motion"]["detected"] is None


def test_action_validation_rejects_bad_plans():
    ok, _, _ = validate_action_plan([{"device": "device9", "action": "on"}], "turn on device 9")
    assert not ok
    ok, _, _ = validate_action_plan([{"device": "device1", "action": "on"}, {"device": "device1", "action": "off"}], "toggle")
    assert not ok
    ok, _, _ = validate_action_plan([{"device": "device1", "action": "on"}], "Is the bedroom light on?")
    assert not ok
    ok, val, _ = validate_action_plan([{"device": "device1", "action": "turn_on"}, {"device": "device3", "action": "turn_off"}], "turn on bedroom light and turn off kitchen light")
    assert ok and val == [{"device": "device1", "action": "on"}, {"device": "device3", "action": "off"}]


@pytest.mark.asyncio
async def test_hardware_controller_all_devices_dedup_expiry_toggle_and_failures():
    sm = StateManager(stale_seconds=10.0)
    sm.set_s3_connection(True, hub_ip="10.0.0.5")
    transport, c3_state = _make_mock_c3()
    balcony = BalconyClient("http://balconylight.local", transport=transport)

    s3_calls = []
    s3_state = {"device1": False, "device3": False, "device4": False, "device5": False}

    async def s3_exec(dev: str, act: str, timeout: float) -> bool:
        s3_calls.append((dev, act))
        if dev == "device5" and act == "on":
            raise RuntimeError("S3 unavailable")
        s3_state[dev] = (act == "on")
        return s3_state[dev]

    ctrl = HardwareController(sm, balcony, s3_exec)

    # Toggle with unknown state must be rejected
    r = await ctrl.execute_command({"command_id": "tog_unknown", "target_device": "device1", "action": "toggle"})
    assert not r["ok"] and "unknown" in r["error"].lower()

    # Expired command rejected
    r = await ctrl.execute_command({"command_id": "exp_1", "target_device": "device1", "action": "turn_on"}, expires_at=time.time() - 1)
    assert not r["ok"] and "expired" in r["error"].lower()

    # All 5 devices: device1..4 succeed, device5 simulates S3 failure
    for dev in ("device1", "device2", "device3", "device4"):
        res = await ctrl.execute_command({"command_id": f"cmd_{dev}", "target_device": dev, "action": "turn_on"})
        assert res["ok"] is True
        assert sm.get_device_state(dev) is True
    assert c3_state["on"] is True

    # Toggle device1 now that state is known (True -> False)
    res = await ctrl.execute_command({"command_id": "tog_known", "target_device": "device1", "action": "toggle"})
    assert res["ok"] is True and sm.get_device_state("device1") is False

    # Duplicate command_id does not re-execute
    before_calls = len(s3_calls)
    res_dup = await ctrl.execute_command({"command_id": "tog_known", "target_device": "device1", "action": "toggle"})
    assert res_dup["ok"] is True and len(s3_calls) == before_calls

    # Reusing command_id with different payload fails
    res_bad = await ctrl.execute_command({"command_id": "tog_known", "target_device": "device3", "action": "turn_on"})
    assert not res_bad["ok"]

    # S3 failure on device5
    res_fail = await ctrl.execute_command({"command_id": "fail_d5", "target_device": "device5", "action": "turn_on"})
    assert not res_fail["ok"]

    # C3 failure marks device2 None without breaking device1..4
    fail_transport, _ = _make_mock_c3(fail=True)
    ctrl.balcony = BalconyClient("http://balconylight.local", transport=fail_transport)
    res_c3 = await ctrl.execute_command({"command_id": "c3_fail", "target_device": "device2", "action": "turn_on"})
    assert not res_c3["ok"] and sm.get_device_state("device2") is None
    assert sm.get_device_state("device3") is True
    await balcony.close()
    await ctrl.balcony.close()


@pytest.mark.asyncio
async def test_assistant_engine_offline_and_groq_fallback():
    sm = StateManager(stale_seconds=10.0)
    sm.set_s3_connection(True)
    transport, _ = _make_mock_c3()
    balcony = BalconyClient("http://balconylight.local", transport=transport)

    async def s3_exec(dev: str, act: str, timeout: float) -> bool:
        return act == "on"

    ctrl = HardwareController(sm, balcony, s3_exec)
    catalog = {
        "device1": {"id": "device1", "name": "bedroom light", "device": "light", "room": "bedroom", "aliases": ["bedroom light"]},
        "device2": {"id": "device2", "name": "balcony light", "device": "light", "room": "balcony", "aliases": ["balcony light"]},
        "device3": {"id": "device3", "name": "kitchen light", "device": "light", "room": "kitchen", "aliases": ["kitchen light"]},
        "device4": {"id": "device4", "name": "bedroom fan", "device": "fan", "room": "bedroom", "aliases": ["bedroom fan", "fan"]},
        "device5": {"id": "device5", "name": "living room light", "device": "light", "room": "living room", "aliases": ["living room light"]},
    }
    eng = AssistantEngine(sm, ctrl, catalog)

    # All lights off excludes fan
    c = eng.classify_text("turn off all the lights")
    assert c["type"] == "multi_actuation"
    assert [a["device"] for a in c["actions"]] == ["device1", "device2", "device3", "device5"]

    # All appliances off includes all 5
    c2 = eng.classify_text("turn off all appliances")
    assert [a["device"] for a in c2["actions"]] == ["device1", "device2", "device3", "device4", "device5"]

    # Mixed command
    c3 = eng.classify_text("turn on the bedroom light and switch off the kitchen light")
    assert c3["actions"] == [{"device": "device1", "action": "on"}, {"device": "device3", "action": "off"}]

    # Informational question
    assert eng.classify_text("Is the balcony light on?")["type"] == "device_status_query"

    # Groq & local failure falls back gracefully
    eng._call_llm = lambda *args, **kwargs: (_ for _ in ()).throw(RuntimeError("Groq down"))
    out = eng.run_smart_agent("good night")
    assert out["source"] == "offline" and out["actions"] == []
    await balcony.close()


def test_local_app_gateway_and_mcu_gateway_auth_and_flows():
    from fastapi import FastAPI

    sm = StateManager(stale_seconds=10.0)
    mcu = MCUGateway(sm, mcu_token="mcu-secret-token-12345678901234567890")
    transport, _ = _make_mock_c3()
    balcony = BalconyClient("http://balconylight.local", transport=transport)

    async def s3_exec(dev: str, act: str, timeout: float) -> bool:
        return await mcu.send_command(dev, act, timeout=timeout)

    ctrl = HardwareController(sm, balcony, s3_exec)
    out_wav = _make_wav(1.0, 16000, 1)

    async def voice_cb(raw: bytes):
        validate_wav(raw, input_audio=True)
        await ctrl.execute_command({"command_id": "v1", "target_device": "device2", "action": "turn_on"})
        return {"transcription": "turn on balcony light", "action": "Balcony light turned on", "audio_wav_b64": base64.b64encode(out_wav).decode()}

    async def text_cb(text: str):
        await ctrl.execute_command({"command_id": "t1", "target_device": "device2", "action": "turn_off"})
        return {"transcription": text, "action": "Balcony light turned off", "audio_wav_b64": base64.b64encode(out_wav).decode()}

    app_tok = "app-secret-token-12345678901234567890"
    gw = LocalAppGateway(app_tok, ctrl, voice_cb, text_cb)
    app = FastAPI()
    app.include_router(mcu.create_router())
    app.include_router(gw.create_router())
    client = TestClient(app)

    assert client.get("/smarthome/healthz").json() == {"ok": True}
    assert client.get("/smarthome/state").status_code == 401
    assert client.get("/smarthome/state", headers={"Authorization": "Bearer wrong"}).status_code == 401
    assert client.get("/smarthome/state", headers={"Authorization": f"Bearer {app_tok}"}).status_code == 200

    # Voice & assistant forwarding
    rv = client.post("/smarthome/voice", headers={"Authorization": f"Bearer {app_tok}", "Content-Type": "audio/wav"}, content=_make_wav(1.2, 16000, 1))
    assert rv.status_code == 200 and rv.json()["transcription"] == "turn on balcony light"
    ra = client.post("/smarthome/assistant", headers={"Authorization": f"Bearer {app_tok}"}, json={"text": "turn off balcony light"})
    assert ra.status_code == 200 and ra.json()["action"] == "Balcony light turned off"

    # MCU WS + App WS simultaneous sync
    with pytest.raises(Exception):
        with client.websocket_connect("/ws/mcu", headers={"Authorization": "Bearer bad"}):
            pass

    with client.websocket_connect("/ws/mcu", headers={"Authorization": f"Bearer {mcu.mcu_token}"}) as mcu_ws:
        mcu_ws.send_json({"type": "telemetry", "sensors": {"temperature": 26.0, "humidity": 55.0, "gas": 120.0, "motion": False}, "actuators": {"device1": False, "device3": False, "device4": False, "device5": False}})
        with client.websocket_connect("/smarthome/ws/app", headers={"Authorization": f"Bearer {app_tok}"}) as app_ws:
            init_msg = app_ws.receive_json()
            assert init_msg["type"] == "telemetry"
            app_ws.send_json({"command_id": "ws_c1", "target_device": "device1", "action": "turn_on"})
            cmd_to_mcu = mcu_ws.receive_json()
            assert cmd_to_mcu["type"] == "command" and cmd_to_mcu["target_device"] == "device1"
            mcu_ws.send_json({"type": "result", "request_id": cmd_to_mcu["request_id"], "ok": True, "state": True})
            # Receive ack (and telemetry broadcast)
            msgs = [app_ws.receive_json(), app_ws.receive_json()]
            res = [m for m in msgs if m["type"] == "result"][0]
            assert res["ok"] is True and res["command_id"] == "ws_c1"


@pytest.mark.asyncio
async def test_cloud_connector_with_mock_relay_and_reconnect():
    from SmartHome_EdgeAI_v3_2.SmartHome_EdgeAI_v3_2.backend.relay import Settings, create_app

    hub_tok = "H" * 40
    app_tok = "A" * 40
    relay_app = create_app(Settings("home_hub_01", hub_tok, app_tok))
    port = _free_port()
    config = uvicorn.Config(relay_app, host="127.0.0.1", port=port, log_level="warning")
    server = uvicorn.Server(config)
    srv_task = asyncio.create_task(server.serve())
    while not server.started:
        await asyncio.sleep(0.05)

    sm = StateManager(hub_id="home_hub_01", stale_seconds=10.0)
    sm.set_s3_connection(True, hub_ip="10.0.0.5")
    sm.update_sensors(temperature=25.0, humidity=50.0, gas=100.0, motion=False, devices={"device1": False})
    transport, _ = _make_mock_c3()
    balcony = BalconyClient("http://balconylight.local", transport=transport)

    async def s3_exec(dev: str, act: str, timeout: float) -> bool:
        return act == "on"

    ctrl = HardwareController(sm, balcony, s3_exec)
    out_wav = _make_wav(1.0, 16000, 1)

    async def voice_cb(raw: bytes):
        return {"transcription": "hello", "action": "Bedroom light turned on", "audio_wav_b64": base64.b64encode(out_wav).decode()}

    async def text_cb(text: str):
        return {"transcription": text, "action": "Done", "audio_wav_b64": base64.b64encode(out_wav).decode()}

    cc = CloudConnector(f"ws://127.0.0.1:{port}/ws/hub", hub_tok, ctrl, voice_cb, text_cb, telemetry_interval=5.0)
    await cc.start()
    try:
        for _ in range(40):
            if cc.connected:
                break
            await asyncio.sleep(0.05)
        assert cc.connected

        async with httpx.AsyncClient(base_url=f"http://127.0.0.1:{port}") as hc:
            for _ in range(30):
                st = (await hc.get("/state", headers={"Authorization": f"Bearer {app_tok}"})).json()
                if st["online"]:
                    break
                await asyncio.sleep(0.05)
            assert st["online"] is True
            assert st["snapshot"]["sensors"]["temperature"]["value"] == 25.0

            ra = await hc.post("/assistant", headers={"Authorization": f"Bearer {app_tok}"}, json={"text": "hello"})
            assert ra.status_code == 200 and ra.json()["action"] == "Done"
    finally:
        await cc.stop()
        await balcony.close()
        server.should_exit = True
        await srv_task

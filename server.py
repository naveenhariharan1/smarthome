"""SmartHome v4.0 Home Server — Edge-AI, Local Hub, MCU Gateway & Cloud Relay Bridge."""
from __future__ import annotations

import asyncio
import base64
import ctypes
import io
import json
import logging
import os
import re
import threading
import time
import uuid
import wave
from concurrent.futures import ThreadPoolExecutor
from contextlib import asynccontextmanager
from typing import Any, Optional

import numpy as np
import pyttsx3
import requests
from dotenv import load_dotenv
from fastapi import FastAPI, HTTPException, Query, Request
from fastapi.responses import FileResponse, Response
from faster_whisper import WhisperModel
from pydantic import BaseModel

from assistant_engine import AssistantEngine, check_wake_word
from cloud_connector import CloudConnector
from hardware_controller import BalconyClient, HardwareController
from local_app_gateway import LocalAppGateway
from mcu_gateway import MCUGateway
from protocol import DEVICES
from state_manager import StateManager

logging.basicConfig(level=logging.INFO, format="%(asctime)s [%(levelname)s] %(message)s")
logger = logging.getLogger("SmartHomeVoiceServer")

load_dotenv()

HUB_ID = os.getenv("HUB_ID", "home_hub_01").strip()
CLOUD_HUB_URL = os.getenv("CLOUD_HUB_URL", "wss://smarthome-relay.onrender.com/ws/hub").strip()
HUB_TOKEN = os.getenv("HUB_TOKEN", "").strip()
APP_TOKEN = os.getenv("APP_TOKEN", "").strip()
MCU_TOKEN = os.getenv("MCU_TOKEN", "").strip()
BALCONY_BASE_URL = os.getenv("BALCONY_BASE_URL", "http://balconylight.local").strip()
BALCONY_TOKEN = os.getenv("BALCONY_TOKEN", "").strip()
TELEMETRY_INTERVAL = float(os.getenv("TELEMETRY_INTERVAL_SECONDS", "10"))
ENABLE_EXTERNAL_STT_FALLBACK = os.getenv("ENABLE_EXTERNAL_STT_FALLBACK", "false").lower() == "true"
ASSEMBLYAI_API_KEY = os.getenv("ASSEMBLYAI_API_KEY", "").strip()

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
AUDIO_CACHE_DIR = os.path.join(BASE_DIR, "audio_cache")
os.makedirs(AUDIO_CACHE_DIR, exist_ok=True)
CATALOG_FILE = os.path.join(BASE_DIR, "device_names.json")

_AUDIO_POOL = ThreadPoolExecutor(max_workers=4, thread_name_prefix="audio")
_TTS_POOL = ThreadPoolExecutor(max_workers=1, thread_name_prefix="tts")
_EPHEMERAL_CLIPS: dict[str, bytes] = {}

DEVICE_CATALOG: dict[str, dict[str, Any]] = {
    "device1": {
        "id": "device1",
        "name": "bedroom light",
        "device": "light",
        "room": "bedroom",
        "aliases": ["device 1", "device1", "bedroom light", "bed room light", "first device", "light 1"],
    },
    "device2": {
        "id": "device2",
        "name": "balcony light",
        "device": "light",
        "room": "balcony",
        "aliases": [
            "device 2", "device2", "second device", "light 2", "second light",
            "porch light", "porch", "outdoor light", "outside light",
            "balcony light", "balcony", "gate light", "patio light",
            "veranda light", "power slide", "power slider",
        ],
    },
    "device3": {
        "id": "device3",
        "name": "kitchen light",
        "device": "light",
        "room": "kitchen",
        "aliases": ["device 3", "device3", "kitchen light", "third device", "light 3"],
    },
    "device4": {
        "id": "device4",
        "name": "bedroom fan",
        "device": "fan",
        "room": "bedroom",
        "aliases": ["device 4", "device4", "bedroom fan", "bed room fan", "fan", "fourth device"],
    },
    "device5": {
        "id": "device5",
        "name": "living room light",
        "device": "light",
        "room": "living room",
        "aliases": ["device 5", "device5", "living room light", "hall light", "fifth device", "light 5", "living room"],
    },
}


def load_saved_catalog() -> None:
    if os.path.exists(CATALOG_FILE):
        try:
            with open(CATALOG_FILE, "r", encoding="utf-8") as f:
                saved = json.load(f)
            for k, v in saved.items():
                if k in DEVICE_CATALOG and isinstance(v, dict):
                    for a in v.get("aliases", []):
                        if a not in DEVICE_CATALOG[k]["aliases"]:
                            DEVICE_CATALOG[k]["aliases"].append(a)
            logger.info("Loaded custom device aliases from disk.")
        except Exception as e:
            logger.warning(f"Could not load device_names.json: {e}")


load_saved_catalog()


def _synthesize_wav_bytes(text: str, *, channels: int = 2) -> bytes:
    """Synthesize text to 16 kHz PCM16 WAV bytes using a dedicated single-thread COM worker."""
    if not threading.current_thread().name.startswith("tts"):
        return _TTS_POOL.submit(_synthesize_wav_bytes, text, channels=channels).result(timeout=15)

    if os.name == "nt":
        try:
            ctypes.windll.ole32.CoInitialize(None)
        except Exception:
            pass

    tmp_path = os.path.join(AUDIO_CACHE_DIR, f"tts_{uuid.uuid4().hex}.tmp.wav")
    try:
        engine = pyttsx3.init()
        engine.setProperty("rate", 175)
        engine.save_to_file(text, tmp_path)
        engine.runAndWait()
        with wave.open(tmp_path, "rb") as wf:
            in_rate = wf.getframerate()
            frames = wf.readframes(wf.getnframes())
            samples = np.frombuffer(frames, dtype=np.int16)

        if in_rate != 16000 and len(samples) > 0:
            num_out = int(len(samples) * 16000 / in_rate)
            samples = np.interp(
                np.linspace(0, len(samples), num_out, endpoint=False),
                np.arange(len(samples)),
                samples,
            ).astype(np.int16)

        float_samples = samples.astype(np.float32)
        peak = float(np.max(np.abs(float_samples))) if len(float_samples) else 0.0
        if peak > 0:
            boosted = (float_samples * (27000.0 / peak)).astype(np.int16)
        else:
            boosted = samples

        out_pcm = np.column_stack((boosted, boosted)).flatten() if channels == 2 else boosted
        buf = io.BytesIO()
        with wave.open(buf, "wb") as out_wf:
            out_wf.setnchannels(channels)
            out_wf.setsampwidth(2)
            out_wf.setframerate(16000)
            out_wf.writeframes(out_pcm.tobytes())
        return buf.getvalue()
    finally:
        if os.path.exists(tmp_path):
            try:
                os.remove(tmp_path)
            except OSError:
                pass


def generate_tts_wav(text: str, out_path: str) -> None:
    try:
        wav_bytes = _synthesize_wav_bytes(text, channels=2)
        with open(out_path, "wb") as f:
            f.write(wav_bytes)
    except Exception as e:
        logger.error(f"[TTS ERROR] Failed for '{text}': {e}")


def pregenerate_actuator_audio() -> None:
    for dev_id, (name, _) in DEVICES.items():
        for act in ("on", "off", "turn_on", "turn_off"):
            phrase = f"{name} is {'on' if 'on' in act else 'off'}."
            path = os.path.join(AUDIO_CACHE_DIR, f"{dev_id}_{act}.wav")
            if not os.path.exists(path):
                generate_tts_wav(phrase, path)


pregenerate_actuator_audio()


def _init_whisper() -> WhisperModel:
    pref = os.getenv("WHISPER_DEVICE", "auto").lower().strip()
    if pref in ("auto", "cuda"):
        try:
            import ctranslate2

            if ctranslate2.get_cuda_device_count() > 0:
                m = WhisperModel("small.en", device="cuda", compute_type="float16")
                logger.info("Local Whisper model (small.en) ready on CUDA GPU!")
                return m
        except Exception as e:
            logger.warning(f"CUDA Whisper init failed ({e}); falling back to CPU.")
    try:
        m = WhisperModel("small.en", device="cpu", compute_type="int8", cpu_threads=8)
        logger.info("Local Whisper model (small.en) ready on CPU int8!")
        return m
    except Exception as e:
        logger.warning(f"small.en failed ({e}), falling back to base.en...")
        return WhisperModel("base.en", device="cpu", compute_type="int8")


whisper_model = _init_whisper()


def transcribe_audio(audio_bytes: bytes) -> str:
    t0 = time.time()
    try:
        with wave.open(io.BytesIO(audio_bytes), "rb") as wf:
            frames = wf.readframes(wf.getnframes())
            audio_np = np.frombuffer(frames, dtype=np.int16).astype(np.float32) / 32768.0
        if len(audio_np) == 0:
            return ""
        audio_np = audio_np - np.mean(audio_np)
        p99 = np.percentile(np.abs(audio_np), 99.5)
        if p99 > 0.005:
            audio_np = np.clip((audio_np / p99) * 0.92, -1.0, 1.0)

        segments, _ = whisper_model.transcribe(
            audio_np,
            beam_size=1,
            language="en",
            initial_prompt=None,
            temperature=0.0,
            condition_on_previous_text=False,
            no_speech_threshold=0.6,
            vad_filter=True,
            vad_parameters=dict(min_silence_duration_ms=300, speech_pad_ms=150),
        )
        text = " ".join(seg.text.strip() for seg in segments).strip()
        logger.info(f"[WHISPER LOCAL] {time.time()-t0:.2f}s: '{text}'")
        return text
    except Exception as e:
        logger.error(f"[WHISPER ERROR] {e}")
        if ENABLE_EXTERNAL_STT_FALLBACK and ASSEMBLYAI_API_KEY:
            logger.info("External STT fallback enabled; querying AssemblyAI...")
            try:
                hdrs = {"authorization": ASSEMBLYAI_API_KEY}
                up = requests.post("https://api.assemblyai.com/v2/upload", headers={**hdrs, "content-type": "application/octet-stream"}, data=audio_bytes, timeout=20)
                up.raise_for_status()
                tr = requests.post("https://api.assemblyai.com/v2/transcript", headers=hdrs, json={"audio_url": up.json()["upload_url"]}, timeout=15)
                tr.raise_for_status()
                tid = tr.json()["id"]
                for _ in range(25):
                    poll = requests.get(f"https://api.assemblyai.com/v2/transcript/{tid}", headers=hdrs, timeout=10).json()
                    if poll["status"] == "completed":
                        return poll.get("text") or ""
                    if poll["status"] == "error":
                        break
                    time.sleep(0.5)
            except Exception as fe:
                logger.error(f"AssemblyAI fallback failed: {fe}")
        return ""


state_manager = StateManager(hub_id=HUB_ID, stale_seconds=30.0)
mcu_gateway = MCUGateway(state_manager, mcu_token=MCU_TOKEN)
balcony_client = BalconyClient(base_url=BALCONY_BASE_URL, token=BALCONY_TOKEN)


async def _s3_executor(device_id: str, action: str, timeout: float) -> bool:
    if mcu_gateway.is_connected():
        return await mcu_gateway.send_command(device_id, action, timeout=timeout)
    if state_manager.hub_ip:
        resp = await asyncio.to_thread(
            requests.get,
            f"http://{state_manager.hub_ip}/actuate?device={device_id}&action={action}",
            timeout=min(timeout, 3.0),
        )
        resp.raise_for_status()
        data = resp.json()
        if not data.get("ok"):
            raise RuntimeError(data.get("error") or "S3 actuation failed")
        return action == "on"
    raise RuntimeError("ESP32-S3 offline")


hardware_controller = HardwareController(state_manager, balcony_client, _s3_executor)
assistant_engine = AssistantEngine(state_manager, hardware_controller, DEVICE_CATALOG)


async def _execute_pipeline(command: str) -> tuple[str, list[dict[str, str]], dict[str, Any]]:
    """Shared execution pipeline for room voice, mobile voice, and mobile text assistant."""
    res = assistant_engine.classify_text(command)
    actions_executed: list[dict[str, str]] = []

    if res.get("type") == "actuation":
        target = res["target_device"]
        act = res["action"]
        ok_list, fail_list = await assistant_engine.execute_actions([{"device": target, "action": act}])
        if ok_list:
            actions_executed = [{"target_device": target, "action": act}]
            reply = f"{DEVICES[target][0]} turned {'on' if act == 'on' else 'off'}."
            res["speak_url"] = f"/tts/actuator/{target}_{act}.wav"
        else:
            reply = fail_list[0]
        return reply, actions_executed, res

    if res.get("type") == "multi_actuation":
        ok_list, fail_list = await assistant_engine.execute_actions(res["actions"])
        actions_executed = [{"target_device": a["device"], "action": a["action"]} for a in res["actions"]]
        if fail_list and not ok_list:
            reply = "; ".join(fail_list)
        elif fail_list:
            reply = f"Completed {', '.join(ok_list)}, but {', '.join(fail_list)}."
        else:
            reply = res.get("reply") or f"Done: {', '.join(ok_list)}."
        return reply, actions_executed, res

    if res.get("type") == "device_status_query":
        dev = res["target_device"]
        st = await hardware_controller.get_device_state(dev)
        name = DEVICES[dev][0]
        reply = f"{name} state is currently unknown." if st is None else f"{name} is {'on' if st else 'off'}."
        return reply, [], res

    if res.get("type") == "sensor_query":
        if res.get("status") == "data_unavailable":
            return res["message"], [], res
        param = res["parameter"]
        val = res["value"]
        if param == "motion":
            reply = "Motion is detected in the room." if val else "No motion detected right now."
        else:
            reply = f"The {param} is {val} {res['unit']}."
        return reply, [], res

    if res.get("type") == "unknown_command":
        return res.get("message", "Could not identify the device."), [], res

    loop = asyncio.get_running_loop()
    agent = await loop.run_in_executor(_AUDIO_POOL, assistant_engine.run_smart_agent, command)
    actions = agent.get("actions") or []
    if actions:
        ok_list, fail_list = await assistant_engine.execute_actions(actions)
        actions_executed = [{"target_device": a["device"], "action": a["action"]} for a in actions]
        if fail_list:
            reply = f"{agent.get('reply', 'Done.')} Warning: {', '.join(fail_list)}."
        else:
            reply = agent.get("reply") or "Done."
    else:
        reply = agent.get("reply") or "Done."
    return re.sub(r"[^\x20-\x7E]", "", reply).strip() or "Done.", actions_executed, res


async def handle_mobile_voice(wav_bytes: bytes) -> dict[str, Any]:
    loop = asyncio.get_running_loop()
    state_manager.set_voice_state("processing")
    try:
        transcript = await loop.run_in_executor(_AUDIO_POOL, transcribe_audio, wav_bytes)
        if not transcript.strip():
            reply = "I did not catch that."
            out_wav = await loop.run_in_executor(_TTS_POOL, lambda: _synthesize_wav_bytes(reply, channels=2))
            return {"transcription": "", "action": reply, "audio_wav_b64": base64.b64encode(out_wav).decode("ascii")}
        state_manager.set_voice_state("executing")
        _, _, cmd = check_wake_word(transcript)
        reply, _, _ = await _execute_pipeline(cmd or transcript)
        state_manager.set_voice_state("speaking")
        out_wav = await loop.run_in_executor(_TTS_POOL, lambda: _synthesize_wav_bytes(reply, channels=2))
        return {"transcription": transcript, "action": reply, "audio_wav_b64": base64.b64encode(out_wav).decode("ascii")}
    finally:
        state_manager.set_voice_state("idle")


async def handle_mobile_assistant(text: str) -> dict[str, Any]:
    loop = asyncio.get_running_loop()
    state_manager.set_voice_state("executing")
    try:
        _, _, cmd = check_wake_word(text)
        reply, _, _ = await _execute_pipeline(cmd or text)
        state_manager.set_voice_state("speaking")
        out_wav = await loop.run_in_executor(_TTS_POOL, lambda: _synthesize_wav_bytes(reply, channels=2))
        return {"transcription": text, "action": reply, "audio_wav_b64": base64.b64encode(out_wav).decode("ascii")}
    finally:
        state_manager.set_voice_state("idle")


cloud_connector = CloudConnector(
    CLOUD_HUB_URL,
    HUB_TOKEN,
    hardware_controller,
    handle_mobile_voice,
    handle_mobile_assistant,
    telemetry_interval=TELEMETRY_INTERVAL,
)
local_app_gateway = LocalAppGateway(
    APP_TOKEN,
    hardware_controller,
    handle_mobile_voice,
    handle_mobile_assistant,
)


def _on_state_changed() -> None:
    cloud_connector.notify_changed()
    if cloud_connector._loop and not cloud_connector._stopping:
        cloud_connector._loop.call_soon_threadsafe(
            lambda: asyncio.create_task(local_app_gateway.broadcast_state())
        )


state_manager.add_change_listener(_on_state_changed)


@asynccontextmanager
async def lifespan(app_instance: FastAPI):
    await hardware_controller.start(poll_interval=2.0)
    await cloud_connector.start()
    try:
        yield
    finally:
        await cloud_connector.stop()
        await hardware_controller.stop()


app = FastAPI(title="SmartHome v4.0 Home Server", lifespan=lifespan)
app.include_router(mcu_gateway.create_router())
app.include_router(local_app_gateway.create_router())


@app.get("/health")
def health() -> dict[str, Any]:
    return {
        "status": "online",
        "hub_id": HUB_ID,
        "s3_ws_connected": mcu_gateway.is_connected(),
        "cloud_connected": cloud_connector.connected,
        "supported_wake_words": ["computer", "hey computer", "jarvis", "alexa", "smart home", "assistant"],
    }


@app.post("/voice")
async def receive_voice(
    request: Request,
    require_wake_word: bool = Query(True, description="Enforce wake word checking"),
) -> dict[str, Any]:
    audio_bytes = await request.body()
    if not audio_bytes:
        raise HTTPException(status_code=400, detail="Empty audio body.")
    if len(audio_bytes) < 44 or audio_bytes[:4] != b"RIFF" or audio_bytes[8:12] != b"WAVE":
        raise HTTPException(status_code=415, detail="Expected a WAV audio file.")

    if request.client and request.client.host not in ("127.0.0.1", "::1", "localhost"):
        state_manager.hub_ip = request.client.host

    loop = asyncio.get_running_loop()
    state_manager.set_voice_state("processing")
    try:
        transcript = await loop.run_in_executor(_AUDIO_POOL, transcribe_audio, audio_bytes)
        ww_detected, matched_ww, command = check_wake_word(transcript)
        direct = assistant_engine.classify_text(transcript)
        is_direct = direct.get("type") in ("actuation", "multi_actuation", "device_status_query") or (
            direct.get("type") == "sensor_query" and direct.get("status") != "data_unavailable"
        )

        if require_wake_word and not ww_detected:
            if is_direct:
                ww_detected = True
                matched_ww = "direct"
                command = transcript
            else:
                return {
                    "success": False,
                    "wake_word_detected": False,
                    "wake_word": None,
                    "transcript": transcript,
                    "command": None,
                    "message": "Wake word not detected.",
                    "result": None,
                }

        if not command:
            return {
                "success": True,
                "wake_word_detected": True,
                "wake_word": matched_ww or "none",
                "transcript": transcript,
                "command": "",
                "result": {"type": "wake_ack", "message": "Ready for command."},
            }

        state_manager.set_voice_state("executing")
        reply, actions_executed, raw_res = await _execute_pipeline(command)

        speak_url = raw_res.get("speak_url")
        if not speak_url:
            wav_bytes = await loop.run_in_executor(_TTS_POOL, lambda: _synthesize_wav_bytes(reply, channels=2))
            clip_id = uuid.uuid4().hex[:12]
            _EPHEMERAL_CLIPS[clip_id] = wav_bytes
            while len(_EPHEMERAL_CLIPS) > 32:
                _EPHEMERAL_CLIPS.pop(next(iter(_EPHEMERAL_CLIPS)))
            speak_url = f"/tts/clip/{clip_id}.wav"

        if actions_executed:
            result_payload: dict[str, Any] = {
                "type": "server_actuated",
                "answer": reply,
                "actions": actions_executed,
                "speak_url": speak_url,
            }
        elif raw_res.get("type") == "sensor_query":
            result_payload = {**raw_res, "answer": reply, "speak_url": speak_url}
        else:
            result_payload = {"type": "general_query", "question": command, "answer": reply, "speak_url": speak_url}

        return {
            "success": True,
            "wake_word_detected": True,
            "wake_word": matched_ww or "none",
            "transcript": transcript,
            "command": command,
            "result": result_payload,
        }
    finally:
        state_manager.set_voice_state("idle")


@app.get("/tts/actuator/{filename}")
def get_actuator_audio(filename: str):
    path = os.path.join(AUDIO_CACHE_DIR, filename)
    if os.path.exists(path):
        return FileResponse(path, media_type="audio/wav")
    raise HTTPException(status_code=404, detail="Audio file not found")


@app.get("/tts/clip/{clip_id}.wav")
def get_ephemeral_clip(clip_id: str):
    data = _EPHEMERAL_CLIPS.get(clip_id)
    if data:
        return Response(content=data, media_type="audio/wav")
    raise HTTPException(status_code=404, detail="Clip expired")


@app.get("/tts/latest.wav")
def get_latest_tts_audio():
    path = os.path.join(AUDIO_CACHE_DIR, "latest.wav")
    if os.path.exists(path):
        return FileResponse(path, media_type="audio/wav")
    raise HTTPException(status_code=404, detail="Latest audio not found")


class SensorUpdate(BaseModel):
    temperature: float | None = None
    humidity: float | None = None
    gas: float | None = None
    gas_alert: bool | None = None
    motion: bool | None = None
    hub_ip: str | None = None
    firmware_version: str | None = None
    devices: dict[str, bool] | None = None


@app.post("/telemetry")
def receive_sensor_data(data: SensorUpdate, request: Request) -> dict[str, Any]:
    ip = data.hub_ip or (request.client.host if request.client and request.client.host not in ("127.0.0.1", "::1", "localhost") else None)
    state_manager.update_sensors(
        temperature=data.temperature,
        humidity=data.humidity,
        gas=data.gas,
        gas_alert=data.gas_alert,
        motion=data.motion,
        hub_ip=ip,
        firmware_version=data.firmware_version,
        devices=data.devices,
    )
    return {"success": True, "message": "Sensor readings updated"}


@app.get("/sensors")
def get_sensor_data() -> dict[str, Any]:
    snap = state_manager.build_snapshot()
    return snap["sensors"]


if __name__ == "__main__":
    import uvicorn
    uvicorn.run("server:app", host="0.0.0.0", port=8000, reload=False, ws_max_size=3_000_000)

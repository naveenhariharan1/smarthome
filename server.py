import os
import time
import re
import logging
from typing import Optional

import requests
from dotenv import load_dotenv
from fastapi import FastAPI, HTTPException, Request, Query
from pydantic import BaseModel

logging.basicConfig(level=logging.INFO, format="%(asctime)s [%(levelname)s] %(message)s")
logger = logging.getLogger("SmartHomeVoiceServer")

load_dotenv()
API_KEY = os.getenv("ASSEMBLYAI_API_KEY")
OPENAI_BASE_URL = os.getenv(
    "OPENAI_BASE_URL",
    "http://127.0.0.1:1234/v1"
)

OPENAI_MODEL = os.getenv("OPENAI_MODEL")

from openai import AsyncOpenAI

openai_client = AsyncOpenAI(
    api_key="lm-studio",
    base_url=OPENAI_BASE_URL
)

if not API_KEY:
    logger.warning("ASSEMBLYAI_API_KEY is not set in .env. Running with mock/fallback support for testing.")

app = FastAPI(title="Smart Home Voice Server with VAD & Wake Word")

ASSEMBLYAI_UPLOAD_URL = "https://api.assemblyai.com/v2/upload"
ASSEMBLYAI_TRANSCRIPT_URL = "https://api.assemblyai.com/v2/transcript"
HEADERS = {"authorization": API_KEY} if API_KEY else {}

sensor_data = {
    "temperature": {"value": 24.5, "unit": "°C"},
    "humidity": {"value": 55.0, "unit": "%"},
    "gas": {"value": 120.0, "unit": "ppm"},
}

# Recognized wake words
WAKE_WORDS = [
    "computer",
    "hey computer",
    "jarvis",
    "hey jarvis",
    "alexa",
    "smart home",
    "assistant",
    "hey assistant",
]


def check_wake_word(text: str) -> tuple[bool, Optional[str], str]:
    """
    Checks if text contains any recognized wake word.
    Returns (wake_word_detected, matched_wake_word, command_text).
    """
    if not text:
        return False, None, ""

    original = text.strip()
    clean = original.lower()
    clean = re.sub(r"^[^\w\s]+", "", clean)

    for ww in sorted(WAKE_WORDS, key=len, reverse=True):
        pattern = r"^(?:hey\s+)?\b" + re.escape(ww) + r"\b[,:\s]*"
        match = re.search(pattern, clean)
        if match:
            command_text = clean[match.end():].strip(" ,:.-?!")
            return True, ww, command_text

        if ww in clean:
            idx = clean.find(ww) + len(ww)
            command_text = clean[idx:].strip(" ,:.-?!")
            return True, ww, command_text

    return False, None, clean


def transcribe_audio(audio_bytes: bytes) -> str:
    """
    Sends WAV audio bytes to AssemblyAI.
    If no API key is set, returns a test transcript for validation.
    """
    if not API_KEY:
        logger.info("[MOCK] No ASSEMBLYAI_API_KEY set; using fallback test transcript.")
        return "computer turn on the living room light"

    upload = requests.post(
        ASSEMBLYAI_UPLOAD_URL,
        headers={
            **HEADERS,
            "content-type": "application/octet-stream",
        },
        data=audio_bytes,
        timeout=60,
    )
    upload.raise_for_status()

    audio_url = upload.json()["upload_url"]

    submitted = requests.post(
        ASSEMBLYAI_TRANSCRIPT_URL,
        headers={
            **HEADERS,
            "content-type": "application/json",
        },
        json={"audio_url": audio_url},
        timeout=30,
    )
    submitted.raise_for_status()

    transcript_id = submitted.json()["id"]

    for _ in range(30):
        poll = requests.get(
            f"{ASSEMBLYAI_TRANSCRIPT_URL}/{transcript_id}",
            headers=HEADERS,
            timeout=20,
        )
        poll.raise_for_status()

        result = poll.json()

        if result["status"] == "completed":
            return result.get("text") or ""

        if result["status"] == "error":
            raise RuntimeError(result.get("error", "Transcription failed"))

        time.sleep(2)

    raise TimeoutError("Transcription timed out")


DEVICE_CATALOG = [
    {
        "id": "device1",
        "name": "bedroom light",
        "aliases": ["bedroom light", "bedroom lamp", "device 1", "device1", "device one"],
        "device": "light",
        "room": "bedroom",
    },
    {
        "id": "device2",
        "name": "porch light",
        "aliases": ["porch light", "outdoor light", "balcony light", "device 2", "device2", "device two"],
        "device": "light",
        "room": "porch",
    },
    {
        "id": "device3",
        "name": "kitchen light",
        "aliases": ["kitchen light", "kitchen lamp", "dining light", "device 3", "device3", "device three"],
        "device": "light",
        "room": "kitchen",
    },
    {
        "id": "device4",
        "name": "bedroom fan",
        "aliases": ["bedroom fan", "fan", "ceiling fan", "device 4", "device4", "device four"],
        "device": "fan",
        "room": "bedroom",
    },
    {
        "id": "device5",
        "name": "living room light",
        "aliases": ["living room light", "living room lamp", "hall light", "device 5", "device5", "device five"],
        "device": "light",
        "room": "living room",
    },
]


def classify_text(text: str) -> dict:
    original = text.strip()
    clean = original.lower()

    action_match = re.search(
        r"\b(turn on|switch on|turn off|switch off|activate|deactivate)\b",
        clean,
    )

    if action_match:
        verb = action_match.group(1)
        action = (
            "off"
            if verb in ("turn off", "switch off", "deactivate")
            else "on"
        )

        # 1. Match against 5 Actuator Devices
        for entry in DEVICE_CATALOG:
            for alias in entry["aliases"]:
                if alias in clean:
                    return {
                        "type": "actuation",
                        "target_device": entry["id"],
                        "device_name": entry["name"],
                        "device": entry["device"],
                        "room": entry["room"],
                        "action": action,
                    }

        # 2. Match generic device and room
        device = None
        if re.search(r"\b(light|lights|lamp)\b", clean):
            device = "light"
        elif re.search(r"\b(fan|fans)\b", clean):
            device = "fan"

        if device:
            room = None
            for room_name in (
                "bedroom",
                "living room",
                "kitchen",
                "porch",
                "bathroom",
            ):
                if room_name in clean:
                    room = room_name
                    break

            # Try to associate generic with one of the 5 devices
            matched_id = None
            matched_name = None
            for entry in DEVICE_CATALOG:
                if entry["device"] == device and (room is None or entry["room"] == room):
                    matched_id = entry["id"]
                    matched_name = entry["name"]
                    break

            return {
                "type": "actuation",
                "target_device": matched_id or "device1",
                "device_name": matched_name or (f"{room} {device}" if room else device),
                "device": device,
                "room": room,
                "action": action,
            }

        return {
            "type": "unknown_command",
            "message": "Control command recognised, but device was not identified.",
            "transcript": original,
        }

 
    sensor_terms = {
        "temperature": ("temperature", "hot", "cold"),
        "humidity": ("humidity", "moisture"),
        "gas": ("gas", "smoke", "air quality"),
    }

    for parameter, terms in sensor_terms.items():
        if any(
            re.search(r"\b" + re.escape(term) + r"\b", clean)
            for term in terms
        ):
            reading = sensor_data.get(parameter)

            if reading is None:
                return {
                    "type": "sensor_query",
                    "parameter": parameter,
                    "status": "data_unavailable",
                    "message": "The latest sensor reading is not available.",
                }

            return {
                "type": "sensor_query",
                "parameter": parameter,
                "value": reading["value"],
                "unit": reading["unit"],
            }

    return {
        "type": "general_query",
        "question": original,
    }


async def generate_general_answer(question: str) -> str:
    """
    Sends a general question to OpenAI
    and returns the generated answer.
    """

    if not OPENAI_MODEL:
        return "The local AI model is not configured."

    try:
        response = await openai_client.responses.create(
            model=OPENAI_MODEL,
            instructions=(
                "You are the voice assistant for a smart home. "
                "Answer general knowledge questions clearly and "
                "concisely. Keep answers suitable for spoken output. "
                "Usually answer in 2 to 4 sentences. "
                "Never invent sensor readings or claim that a "
                "device has been controlled."
            ),
            input=question,
            max_output_tokens=200,
        )

        return response.output_text.strip()

    except Exception:
        logger.exception("OpenAI answer generation failed.")
        return "Sorry, I couldn't generate an answer right now."

@app.get("/health")
def health():
    return {
        "status": "online",
        "api_key_configured": bool(API_KEY),
        "supported_wake_words": WAKE_WORDS,
    }


@app.post("/voice")
async def receive_voice(
    request: Request,
    require_wake_word: bool = Query(True, description="Enforce wake word checking")
):
    audio_bytes = await request.body()

    if not audio_bytes:
        raise HTTPException(status_code=400, detail="Empty audio body.")

    if (
        len(audio_bytes) < 44
        or audio_bytes[:4] != b"RIFF"
        or audio_bytes[8:12] != b"WAVE"
    ):
        raise HTTPException(
            status_code=415,
            detail="Expected a WAV audio file.",
        )

    try:
        transcript = transcribe_audio(audio_bytes)
        logger.info(f"Received audio -> Transcribed: '{transcript}'")

        ww_detected, matched_ww, command = check_wake_word(transcript)

        if require_wake_word and not ww_detected:
            logger.info(f"Wake word NOT detected in: '{transcript}'")
            return {
                "success": False,
                "wake_word_detected": False,
                "wake_word": None,
                "transcript": transcript,
                "command": None,
                "message": f"Wake word not detected. Please say 'Computer' or 'Jarvis' before your command.",
                "result": None,
            }

        logger.info(f"Wake word '{matched_ww}' detected! Command to execute: '{command}'")

        if not command:
            # User only said the wake word
            result = {
                "type": "wake_ack",
                "message": f"Wake word '{matched_ww}' recognized. Ready for command.",
            }
        else:
            result = classify_text(command)

            if result.get("type") == "general_query":
                answer = await generate_general_answer(
                 result["question"]
                    )

                result["answer"] = answer

        return {
            "success": True,
            "wake_word_detected": True,
            "wake_word": matched_ww or "none",
            "transcript": transcript,
            "command": command,
            "result": result,
        }

    except requests.RequestException as error:
        raise HTTPException(
            status_code=502,
            detail=f"Speech service request failed: {error}",
        )
    except Exception as error:
        raise HTTPException(status_code=502, detail=str(error))


class SensorUpdate(BaseModel):
    temperature: float | None = None
    humidity: float | None = None
    gas: float | None = None


@app.post("/telemetry")
def receive_sensor_data(data: SensorUpdate):
    if data.temperature is not None:
        sensor_data["temperature"] = {
            "value": data.temperature,
            "unit": "°C",
        }

    if data.humidity is not None:
        sensor_data["humidity"] = {
            "value": data.humidity,
            "unit": "%",
        }

    if data.gas is not None:
        sensor_data["gas"] = {
            "value": data.gas,
            "unit": "ppm",
        }

    return {
        "success": True,
        "message": "Sensor readings updated",
    }


@app.get("/sensors")
def get_sensor_data():
    return sensor_data

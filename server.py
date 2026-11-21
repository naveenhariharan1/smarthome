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
OPENAI_MODEL = os.getenv("OPENAI_MODEL", "google/gemma-4-e4b")

import asyncio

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

# Recognized wake words with common phonetic variations
WAKE_WORDS = [
    "computer",
    "computers",
    "computer's",
    "compute",
    "hey computer",
    "hey computers",
    "jarvis",
    "hey jarvis",
    "alexa",
    "smart home",
    "assistant",
    "hey assistant",
]


def check_wake_word(text: str) -> tuple[bool, Optional[str], str]:
    """
    Checks if text contains any recognized wake word with flexible phonetic tolerance.
    Returns (wake_word_detected, matched_wake_word, command_text).
    """
    if not text:
        return False, None, ""

    original = text.strip()
    clean = original.lower()
    clean = re.sub(r"^[^\w\s]+", "", clean)

    # 1. Flexible regex for any leading "comput..." word or common natural variants
    comp_match = re.search(
        r"^(?:hey\s+)?\b(?:comput\w*|come\s+your|come\s+you|could\s+you|can\s+you|commuter|counter|call\s+peter)\b[,:\s]*",
        clean,
    )
    if comp_match:
        command_text = clean[comp_match.end():].strip(" ,:.-?!")
        return True, "computer", command_text

    # 2. Check catalog wake words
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


import os
import io
import re
import time
import wave
import numpy as np
import pyttsx3
from fastapi.responses import FileResponse
from faster_whisper import WhisperModel

AUDIO_CACHE_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "audio_cache")
os.makedirs(AUDIO_CACHE_DIR, exist_ok=True)

def generate_tts_wav(text: str, out_path: str):
    """
    Synthesizes text into 16 kHz 16-bit stereo PCM WAV with digital volume boost
    for clear, loud, non-distorted playback on small speakers via MAX98357A.
    """
    tmp_path = out_path + ".tmp.wav"
    try:
        engine = pyttsx3.init()
        engine.setProperty("rate", 175)
        engine.save_to_file(text, tmp_path)
        engine.runAndWait()

        with wave.open(tmp_path, "rb") as wf:
            in_rate = wf.getframerate()
            frames = wf.readframes(wf.getnframes())
            samples = np.frombuffer(frames, dtype=np.int16)

        if in_rate != 16000:
            num_out = int(len(samples) * 16000 / in_rate)
            samples = np.interp(
                np.linspace(0, len(samples), num_out, endpoint=False),
                np.arange(len(samples)),
                samples
            ).astype(np.int16)

        # Apply digital gain boost (+7dB) with soft limiter to prevent clipping
        boosted = np.clip(samples.astype(np.float32) * 2.3, -31500, 31500).astype(np.int16)

        # Replicate mono to both Left and Right stereo channels so MAX98357A outputs full volume
        stereo = np.column_stack((boosted, boosted)).flatten()

        with wave.open(out_path, "wb") as wf:
            wf.setnchannels(2)  # Stereo
            wf.setsampwidth(2)   # 16-bit
            wf.setframerate(16000)
            wf.writeframes(stereo.tobytes())

        if os.path.exists(tmp_path):
            os.remove(tmp_path)
    except Exception as e:
        logger.error(f"[TTS ERROR] Failed to generate TTS for '{text}': {e}")

def pregenerate_actuator_audio():
    """
    Pre-generates all device actuation confirmations so latency is 0.0 ms.
    """
    device_names = {
        "device1": "Bedroom light",
        "device2": "Porch light",
        "device3": "Kitchen light",
        "device4": "Bedroom fan",
        "device5": "Living room light",
    }
    for dev_id, name in device_names.items():
        for act in ["on", "off", "turn_on", "turn_off"]:
            phrase = f"{name} is on." if "on" in act else f"{name} is off."
            path = os.path.join(AUDIO_CACHE_DIR, f"{dev_id}_{act}.wav")
            logger.info(f"[TTS PREGEN] Generating: {dev_id}_{act}.wav -> '{phrase}'")
            generate_tts_wav(phrase, path)

pregenerate_actuator_audio()

# Initialize local Whisper model (small.en, 244M params, int8 on 8 CPU threads for natural speech robustness)
logger.info("Loading local Whisper model (small.en)...")
try:
    whisper_model = WhisperModel("small.en", device="cpu", compute_type="int8", cpu_threads=8)
    logger.info("Local Whisper model (small.en) ready!")
except Exception as e:
    logger.warning(f"Failed to load small.en ({e}), falling back to base.en...")
    whisper_model = WhisperModel("base.en", device="cpu", compute_type="int8")
    logger.info("Local Whisper model (base.en) ready!")

def transcribe_audio(audio_bytes: bytes) -> str:
    """
    Transcribes WAV audio bytes locally using faster-whisper small.en.
    Applies DC offset removal, percentile normalization, domain priming (initial_prompt),
    and beam search for high accuracy on natural, accented speech.
    """
    t0 = time.time()
    try:
        # Decode WAV bytes directly into float32 numpy array
        with wave.open(io.BytesIO(audio_bytes), "rb") as wf:
            frames = wf.readframes(wf.getnframes())
            audio_np = np.frombuffer(frames, dtype=np.int16).astype(np.float32) / 32768.0

        if len(audio_np) == 0:
            return ""

        # 1. DC offset removal
        audio_np = audio_np - np.mean(audio_np)

        # 2. Robust percentile normalization (boosts quiet voice without being tricked by pops/clicks)
        p99 = np.percentile(np.abs(audio_np), 99.5)
        if p99 > 0.005:
            audio_np = np.clip((audio_np / p99) * 0.92, -1.0, 1.0)

        # 3. Context priming prompt: primes Whisper language model on our exact keywords
        prompt = (
            "Computer, turn on bedroom light, turn off kitchen light, "
            "porch light, bedroom fan, living room light, what is the temperature, explain photosynthesis."
        )

        # 4. Beam search (beam_size=2) without vad_filter (audio is already pre-filtered by ESP32 VAD)
        segments, info = whisper_model.transcribe(
            audio_np,
            beam_size=2,
            language="en",
            initial_prompt=prompt,
            vad_filter=False,
        )
        text = " ".join([seg.text.strip() for seg in segments]).strip()
        elapsed = time.time() - t0
        logger.info(f"[WHISPER LOCAL] Completed in {elapsed:.2f}s: '{text}'")
        return text
    except Exception as e:
        logger.error(f"[WHISPER ERROR] Local transcription failed: {e}")
        # Fallback to AssemblyAI if configured
        if API_KEY:
            logger.info("Attempting AssemblyAI fallback...")
            try:
                upload = requests.post(
                    ASSEMBLYAI_UPLOAD_URL,
                    headers={**HEADERS, "content-type": "application/octet-stream"},
                    data=audio_bytes,
                    timeout=30,
                )
                upload.raise_for_status()
                audio_url = upload.json()["upload_url"]
                submitted = requests.post(
                    ASSEMBLYAI_TRANSCRIPT_URL,
                    headers={**HEADERS, "content-type": "application/json"},
                    json={"audio_url": audio_url},
                    timeout=30,
                )
                submitted.raise_for_status()
                t_id = submitted.json()["id"]
                for _ in range(15):
                    poll = requests.get(f"{ASSEMBLYAI_TRANSCRIPT_URL}/{t_id}", headers=HEADERS, timeout=10)
                    poll.raise_for_status()
                    res = poll.json()
                    if res["status"] == "completed":
                        return res.get("text") or ""
                    if res["status"] == "error":
                        break
                    time.sleep(1)
            except Exception as fe:
                logger.error(f"AssemblyAI fallback also failed: {fe}")
        return ""


DEVICE_CATALOG = {
    "device1": {
        "id": "device1",
        "name": "bedroom light",
        "device": "light",
        "room": "bedroom",
        "aliases": ["device 1", "device1", "bedroom light", "bed room light", "first device", "light 1"],
    },
    "device2": {
        "id": "device2",
        "name": "porch light",
        "device": "light",
        "room": "porch",
        "aliases": ["device 2", "device2", "porch light", "outdoor light", "second device", "light 2"],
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


def classify_text(text: str) -> dict:
    original = text.strip()
    clean = original.lower()

    action = None
    if re.search(r"\b(turn off|switch off|deactivate|stop|shut down|off)\b", clean):
        action = "off"
    elif re.search(r"\b(turn on|switch on|activate|start|on)\b", clean):
        action = "on"

    if action:
        matched_device = None

        # 1. Check direct aliases or exact name in clean string
        for dev_key, dev_info in DEVICE_CATALOG.items():
            for alias in dev_info["aliases"]:
                if alias in clean:
                    matched_device = dev_info
                    break
            if matched_device:
                break

        # 2. Match by room + device type
        if not matched_device:
            for dev_key, dev_info in DEVICE_CATALOG.items():
                if dev_info["room"] in clean and dev_info["device"] in clean:
                    matched_device = dev_info
                    break

        # 3. Match generic device keyword if unique
        if not matched_device:
            if re.search(r"\b(fan|fans)\b", clean):
                matched_device = DEVICE_CATALOG["device4"]  # bedroom fan is the only fan
            elif re.search(r"\b(porch)\b", clean):
                matched_device = DEVICE_CATALOG["device2"]
            elif re.search(r"\b(kitchen)\b", clean):
                matched_device = DEVICE_CATALOG["device3"]
            elif re.search(r"\b(living room|hall)\b", clean):
                matched_device = DEVICE_CATALOG["device5"]
            elif re.search(r"\b(light|lights|lamp)\b", clean):
                # Default light to device1 (bedroom light)
                matched_device = DEVICE_CATALOG["device1"]

        if matched_device:
            return {
                "type": "actuation",
                "target_device": matched_device["id"],
                "device_name": matched_device["name"],
                "device": matched_device["device"],
                "room": matched_device["room"],
                "action": action,
            }

        return {
            "type": "unknown_command",
            "message": "Control command recognised, but device was not identified.",
            "transcript": original,
        }

    sensor_terms = {
        "temperature": ("temperature", "hot", "cold", "temp"),
        "humidity": ("humidity", "moisture"),
        "gas": ("gas", "smoke", "air quality"),
        "distance": ("distance", "obstacle", "range", "ultrasonic", "proximity"),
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


def clean_ai_answer(raw_text: str) -> str:
    """
    Cleans raw AI output: removes thought tags, markdown headers, reasoning
    notes like '**Refine and shorten or apply constraints**', asterisks, and prefixes.
    """
    # Remove XML / thinking tags
    text = re.sub(r"<think>.*?</think>", "", raw_text, flags=re.DOTALL)
    text = re.sub(r"<thought>.*?</thought>", "", text, flags=re.DOTALL)

    lines = [l.strip() for l in text.split("\n") if l.strip()]
    cleaned_lines = []
    for line in lines:
        lower = line.lower()
        # Filter out meta headers or thinking directives from reasoning models
        if re.match(r"^(\*\*|\#+|\*)\s*(refine|shorten|apply|constraint|thought|thinking|summary|note|draft|step)", lower):
            continue
        if re.match(r"^\*\*[^*]+\*\*$", line):  # e.g. **Refine and shorten or apply constraints**
            continue
        if line.startswith("#"):
            continue
        cleaned_lines.append(line)

    clean_text = " ".join(cleaned_lines) if cleaned_lines else text
    # Strip markdown symbols (*, #, `, _)
    clean_text = re.sub(r"[\*#`_]", "", clean_text)
    # Strip leading "AI:" or "Answer:"
    clean_text = re.sub(r"^(AI:|Answer:)\s*", "", clean_text, flags=re.IGNORECASE)
    # Normalize extra whitespace
    clean_text = re.sub(r"\s+", " ", clean_text).strip()
    return clean_text


def generate_general_answer(question: str) -> str:
    """
    Sends a general question to LM Studio's local OpenAI-compatible endpoint
    using standard requests, and returns a concise answer suitable for the screen.
    """
    model_name = OPENAI_MODEL or "google/gemma-4-e4b"
    url = f"{OPENAI_BASE_URL.rstrip('/')}/chat/completions"

    logger.info(f"[LM STUDIO] Asking local AI ({model_name}): '{question}'")
    try:
        payload = {
            "model": model_name,
            "messages": [
                {
                    "role": "user",
                    "content": f"Answer this question in 1 or 2 short, simple plain text sentences (under 30 words) for a small display, with no formatting or markdown: {question}",
                },
            ],
            "max_tokens": 500,
            "temperature": 0.5,
        }
        resp = requests.post(url, json=payload, timeout=25)
        resp.raise_for_status()
        data = resp.json()
        msg = data["choices"][0]["message"]
        content = (msg.get("content") or "").strip()
        reasoning = (msg.get("reasoning_content") or "").strip()

        if content:
            raw_answer = content
        elif reasoning:
            lines = [l.strip() for l in reasoning.split("\n") if l.strip()]
            raw_answer = lines[-1] if lines else "I found an answer."
        else:
            raw_answer = "No answer generated."

        answer = clean_ai_answer(raw_answer)
        logger.info(f"[LM STUDIO] Cleaned Answer: '{answer}'")
        return answer
    except Exception as e:
        logger.exception(f"[LM STUDIO ERROR] Failed to query local AI: {e}")
        return "I could not reach the local AI in LM Studio."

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

        # Smart Command Bypass: If wake word wasn't explicitly spoken, but user gave an unambiguous smart-home command
        # (e.g. "turn on bedroom light", "kitchen light off", "fan on", "what is the temperature"), accept it directly!
        direct_classification = classify_text(transcript)
        is_direct_actuation = direct_classification.get("type") == "actuation"
        is_direct_sensor = direct_classification.get("type") == "sensor_query" and direct_classification.get("status") != "data_unavailable"

        if require_wake_word and not ww_detected:
            if is_direct_actuation or is_direct_sensor:
                logger.info(f"Direct smart-home command matched without explicit wake word: '{transcript}'")
                ww_detected = True
                matched_ww = "direct"
                command = transcript
            else:
                logger.info(f"Wake word NOT detected in: '{transcript}'")
                return {
                    "success": False,
                    "wake_word_detected": False,
                    "wake_word": None,
                    "transcript": transcript,
                    "command": None,
                    "message": "Wake word not detected. Please say 'Computer' or name a command directly (e.g. 'Turn on bedroom light').",
                    "result": None,
                }

        logger.info(f"Wake word/Direct '{matched_ww}' detected! Command to execute: '{command}'")

        if not command:
            # User only said the wake word
            result = {
                "type": "wake_ack",
                "message": f"Wake word '{matched_ww}' recognized. Ready for command.",
            }
        else:
            result = classify_text(command)

            if result.get("type") == "actuation":
                target = result.get("target_device")
                action = result.get("action")
                result["speak_url"] = f"/tts/actuator/{target}_{action}.wav"

            elif result.get("type") == "general_query":
                answer = await asyncio.to_thread(generate_general_answer, result["question"])
                # Strip any non-ASCII characters / emojis so the TFT and TTS don't render Chinese/foreign artifacts
                clean_answer = re.sub(r"[^\x20-\x7E]", "", answer).strip()
                result["answer"] = clean_answer
                # Synthesize TTS audio for speaker
                latest_wav_path = os.path.join(AUDIO_CACHE_DIR, "latest.wav")
                await asyncio.to_thread(generate_tts_wav, clean_answer, latest_wav_path)
                result["speak_url"] = "/tts/latest.wav"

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


@app.get("/tts/actuator/{filename}")
def get_actuator_audio(filename: str):
    path = os.path.join(AUDIO_CACHE_DIR, filename)
    if os.path.exists(path):
        return FileResponse(path, media_type="audio/wav")
    raise HTTPException(status_code=404, detail="Audio file not found")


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

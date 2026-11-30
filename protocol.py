"""Shared strict protocol models and WAV validation for SmartHome v4.0."""
from __future__ import annotations

import base64
import binascii
import io
import wave
from typing import Literal

from pydantic import BaseModel, ConfigDict, Field, StrictBool, field_validator

DEVICES: dict[str, tuple[str, Literal["light", "fan"]]] = {
    "device1": ("Bedroom Light", "light"),
    "device2": ("Balcony Light", "light"),
    "device3": ("Kitchen Light", "light"),
    "device4": ("Bedroom Fan", "fan"),
    "device5": ("Living Room Light", "light"),
}

VOICE_STATES = (
    "idle",
    "listening",
    "recording",
    "processing",
    "executing",
    "speaking",
)

MAX_WAV = 32_000 * 30 + 4096
MAX_WS = 3_000_000
MAX_OUT_WAV_B64 = 1_400_000


class StrictModel(BaseModel):
    model_config = ConfigDict(extra="forbid", allow_inf_nan=False)


class Temperature(StrictModel):
    value: float | None = Field(default=None, ge=-40.0, le=80.0)
    unit: Literal["°C"] = "°C"


class Humidity(StrictModel):
    value: float | None = Field(default=None, ge=0.0, le=100.0)
    unit: Literal["%"] = "%"


class Gas(StrictModel):
    value: float | None = Field(default=None, ge=0.0)
    unit: Literal["ppm"] = "ppm"
    alert: StrictBool = False


class Motion(StrictModel):
    detected: StrictBool | None = None


class Sensors(StrictModel):
    temperature: Temperature
    humidity: Humidity
    gas: Gas
    motion: Motion


class Actuator(StrictModel):
    name: str
    state: StrictBool | None = None
    type: Literal["light", "fan"]
    wireless: StrictBool = False


class Snapshot(StrictModel):
    hub_id: str
    status: Literal["online", "offline"] = "online"
    timestamp: float
    hub_ip: str | None = None
    voice_state: Literal[
        "idle", "listening", "recording", "processing", "executing", "speaking"
    ] = "idle"
    firmware_version: str | None = None
    sensors: Sensors
    actuators: dict[str, Actuator]

    @field_validator("actuators")
    @classmethod
    def exact_devices(cls, v: dict[str, Actuator]) -> dict[str, Actuator]:
        if set(v) != set(DEVICES):
            raise ValueError("exactly five device IDs (device1..device5) required")
        for key, (name, kind) in DEVICES.items():
            act = v[key]
            if act.name != name or act.type != kind or act.wireless != (key == "device2"):
                raise ValueError(f"device metadata mismatch for {key}")
        return v


class Command(StrictModel):
    command_id: str = Field(min_length=1, max_length=100, pattern=r"^[a-zA-Z0-9_-]+$")
    target_device: Literal["device1", "device2", "device3", "device4", "device5"]
    action: Literal["turn_on", "turn_off", "toggle"]


class TextRequest(StrictModel):
    text: str = Field(min_length=1, max_length=1000)

    @field_validator("text")
    @classmethod
    def nonblank(cls, v: str) -> str:
        if not v.strip():
            raise ValueError("text must not be blank")
        return v.strip()


def validate_wav(raw: bytes, *, input_audio: bool = True) -> None:
    if len(raw) > MAX_WAV:
        raise ValueError("audio too large")
    try:
        with wave.open(io.BytesIO(raw), "rb") as f:
            channels = f.getnchannels()
            rate = f.getframerate()
            nframes = f.getnframes()
            if f.getcomptype() != "NONE" or f.getsampwidth() != 2:
                raise ValueError("expected PCM16 WAV")
            if input_audio and channels != 1:
                raise ValueError("expected mono PCM16 WAV")
            if not input_audio and channels not in (1, 2):
                raise ValueError("expected mono or stereo PCM16 WAV")
            if input_audio and rate != 16000:
                raise ValueError("expected 16 kHz WAV input")
            if not (8000 <= rate <= 48000):
                raise ValueError("unsupported sample rate")
            if input_audio and not (rate <= nframes <= rate * 30):
                raise ValueError("input audio duration must be 1-30 seconds")
            if not input_audio and not (0 < nframes <= rate * 30):
                raise ValueError("invalid output audio duration")
            expected_bytes = nframes * channels * 2
            if len(f.readframes(nframes)) != expected_bytes:
                raise ValueError("truncated WAV")
    except (wave.Error, EOFError, OSError) as e:
        raise ValueError("invalid WAV") from e


class VoiceResult(StrictModel):
    transcription: str = Field(max_length=8000)
    action: str = Field(max_length=8000)
    audio_wav_b64: str = Field(max_length=MAX_OUT_WAV_B64)

    @field_validator("audio_wav_b64")
    @classmethod
    def check_audio(cls, v: str) -> str:
        try:
            raw = base64.b64decode(v, validate=True)
        except (ValueError, binascii.Error) as e:
            raise ValueError("invalid base64 audio") from e
        validate_wav(raw, input_audio=False)
        return v

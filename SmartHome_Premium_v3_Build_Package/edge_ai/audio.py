"""Local STT and TTS adapters; no audio is sent to a cloud speech service."""
from __future__ import annotations

import asyncio
import io
import os
import shutil
import subprocess
import tempfile
import threading
import wave
from array import array
from functools import lru_cache
from pathlib import Path
import sys

from backend.protocol import validate_wav


class WhisperSTT:
    def __init__(self, model='small.en', threads=8):
        self.model_name = model
        self.threads = threads
        self.model = None
        self.lock = threading.Lock()

    def _transcribe(self, raw: bytes) -> str:
        # A timed-out asyncio waiter does not stop the native decoder. Never
        # launch another decoder concurrently in that situation.
        if not self.lock.acquire(blocking=False):
            raise RuntimeError('STT busy')
        try:
            if self.model is None:
                from faster_whisper import WhisperModel
                self.model = WhisperModel(self.model_name, device='cpu', compute_type='int8', cpu_threads=self.threads)
            segments, _ = self.model.transcribe(io.BytesIO(raw), language='en', beam_size=3, vad_filter=True, condition_on_previous_text=False)
            return ' '.join(s.text.strip() for s in segments).strip()
        finally:
            self.lock.release()

    async def __call__(self, raw: bytes) -> str:
        validate_wav(raw)
        return await asyncio.to_thread(self._transcribe, raw)


def normalize_wav(raw: bytes, rate=16000) -> bytes:
    """Mono PCM16, linear resampling and peak normalization (no clipping)."""
    with wave.open(io.BytesIO(raw), 'rb') as f:
        if f.getsampwidth() != 2 or f.getnchannels() != 1 or f.getcomptype() != 'NONE':
            raise ValueError('TTS must supply mono PCM16 WAV')
        source_rate = f.getframerate()
        if not 8000 <= source_rate <= 48000 or not 0 < f.getnframes() <= source_rate * 30:
            raise ValueError('Invalid TTS duration or sample rate')
        samples = array('h', f.readframes(f.getnframes()))
    if sys.byteorder != 'little':
        samples.byteswap()
    if not samples:
        raise ValueError('Empty audio')
    peak = max(abs(x) for x in samples)
    gain = min(4.0, 26000 / max(1, peak))
    output = array('h')
    for i in range(max(1, int(len(samples) * rate / source_rate))):
        pos = i * source_rate / rate
        left = min(int(pos), len(samples) - 1)
        frac = pos - left
        value = samples[left] * (1 - frac) + samples[min(left + 1, len(samples)-1)] * frac
        output.append(max(-32768, min(32767, round(value * gain))))
    if sys.byteorder != 'little':
        output.byteswap()
    result = io.BytesIO()
    with wave.open(result, 'wb') as f:
        f.setparams((1, 2, rate, 0, 'NONE', 'not compressed'))
        f.writeframes(output.tobytes())
    data = result.getvalue()
    validate_wav(data)
    return data


class LocalTTS:
    """Offline eSpeak NG/eSpeak with a bounded in-memory normalized WAV cache.
    Replace with the existing cached TTS callback if you prefer its voice.
    """
    def __init__(self, executable=None):
        self.executable = executable or os.getenv('TTS_EXECUTABLE') or shutil.which('espeak-ng') or shutil.which('espeak')
        if not self.executable:
            raise RuntimeError('Install eSpeak NG or inject your local TTS callback')

    @lru_cache(maxsize=32)
    def _speak(self, text: str) -> bytes:
        with tempfile.TemporaryDirectory(prefix='smarthome-tts-') as folder:
            path = Path(folder) / 'reply.wav'
            subprocess.run([self.executable, '-v', 'en', '-s', '165', '-w', str(path), '--stdin'],
                           input=text[:450], text=True, check=True, timeout=10, capture_output=True)
            return normalize_wav(path.read_bytes())

    async def __call__(self, text: str) -> bytes:
        return await asyncio.to_thread(self._speak, text)

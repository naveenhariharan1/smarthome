"""Single voice pipeline shared by room microphone and mobile voice requests."""
from __future__ import annotations

import asyncio
import io
import wave
from contextlib import suppress

from backend.protocol import validate_wav


def silent_wav() -> bytes:
    out = io.BytesIO()
    with wave.open(out, 'wb') as f:
        f.setparams((1, 2, 16000, 0, 'NONE', 'not compressed'))
        f.writeframes(b'\x00\x00' * 1600)
    return out.getvalue()


class VoiceService:
    def __init__(self, intelligence, stt, tts, status_changed=lambda state: None):
        self.intelligence = intelligence
        self.stt = stt
        self.tts = tts
        self.status_changed = status_changed
        self.lock = asyncio.Lock()

    async def _respond(self, text: str) -> tuple[str, str, bytes]:
        self.status_changed('executing')
        try:
            action = await asyncio.wait_for(self.intelligence.execute(text), 25)
        except Exception:
            action = 'Command outcome unavailable; check appliance states.'
        self.status_changed('speaking')
        try:
            audio = await asyncio.wait_for(self.tts(action), 6)
            validate_wav(audio, input_audio=False)
        except Exception:
            audio = silent_wav()
            action += ' Audio confirmation unavailable.'
        return text, action, audio

    async def from_text(self, text: str) -> tuple[str, str, bytes]:
        if not text.strip() or len(text) > 1000:
            raise ValueError('Expected 1–1000 characters')
        if self.lock.locked():
            return text, 'Voice assistant busy; try again.', silent_wav()
        async with self.lock:
            try:
                return await self._respond(text)
            finally:
                self.status_changed('idle')

    async def __call__(self, raw: bytes) -> tuple[str, str, bytes]:
        validate_wav(raw)
        if self.lock.locked():
            return '', 'Voice assistant busy; try again.', silent_wav()
        async with self.lock:
            try:
                self.status_changed('processing')
                try:
                    text = await asyncio.wait_for(self.stt(raw), 20)
                except Exception:
                    return '', 'Speech recognition unavailable; no command executed.', silent_wav()
                return await self._respond(text)
            finally:
                self.status_changed('idle')

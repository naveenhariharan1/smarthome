"""Install into the existing FastAPI app without replacing its hardware routes."""
from __future__ import annotations

import os
from connector.hardware_adapter import BalconyNode, HardwareAdapter
from connector.integration_example import install_bridge
from .audio import WhisperSTT, LocalTTS
from .intelligence import Intelligence, RulePlanner, CompatibleLLM
from .service import VoiceService


class EdgeSystem:
    def __init__(self, hardware, voice, planner):
        self.hardware = hardware
        self.voice = voice
        self.planner = planner

    async def start(self):
        await self.hardware.start()

    async def stop(self):
        try:
            await self.hardware.stop()
        finally:
            if isinstance(self.planner, CompatibleLLM):
                await self.planner.close()

    def notify_changed(self):
        self.hardware.notify_changed()

    def set_voice_state(self, state):
        self.hardware.set_voice_state(state)


def install_edge_system(app, read_s3_snapshot, apply_s3_command, *, stt=None, tts=None, balcony=None, planner=None):
    """Callbacks must be async; apply_s3_command must wait for real state confirmation."""
    hardware = HardwareAdapter(read_s3_snapshot, apply_s3_command, balcony or BalconyNode(
        base=os.getenv('C3_BASE_URL', 'http://balconylight.local'),
        command_method=os.getenv('C3_COMMAND_METHOD', 'GET'),
        state_path=os.getenv('C3_STATE_PATH', 'state')))
    if planner is None:
        base = os.getenv('LLM_BASE_URL')
        planner = CompatibleLLM(base, os.environ['LLM_MODEL'], os.getenv('LLM_API_KEY', '')) if base else RulePlanner()
    voice = VoiceService(Intelligence(planner, hardware), stt or WhisperSTT(), tts or LocalTTS(), hardware.set_voice_state)
    hardware.bridge = install_bridge(app, hardware.snapshot, hardware.actuate, voice, text_assistant=voice.from_text)
    return EdgeSystem(hardware, voice, planner)

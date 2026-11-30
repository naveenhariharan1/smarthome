"""Copy the following pattern into the existing local FastAPI server.

Pass YOUR functions to install_bridge; this file deliberately has no GPIO or
HTTP endpoint assumptions. All callbacks are async and hardware-specific.
"""
import os, base64
from backend.relay import Settings, create_app
from connector.home_connector import HomeConnector, Endpoint


def install_bridge(app, read_snapshot, apply_command, recognize_execute_speak, *, text_assistant=None):
    """Call once before the application starts. See README for callback contracts."""
    hub_id=os.getenv('HUB_ID','home_hub_01')
    local=Settings(hub_id,os.environ['LAN_HUB_TOKEN'],os.environ['APP_TOKEN'])
    app.mount('/smarthome',create_app(local))
    endpoints=[Endpoint(os.getenv('LAN_HUB_URL','ws://127.0.0.1:8000/smarthome/ws/hub'),local.hub_token)]
    if os.getenv('CLOUD_HUB_URL'):
        endpoints.append(Endpoint(os.environ['CLOUD_HUB_URL'],os.environ['HUB_TOKEN']))

    async def voice(wav_bytes):
        # Your existing Whisper + intent dispatch + TTS function must return
        # transcription, human-readable action, and mono PCM16 WAV bytes.
        text, action, reply_wav = await recognize_execute_speak(wav_bytes)
        return {'transcription':text,'action':action,'audio_wav_b64':base64.b64encode(reply_wav).decode('ascii')}

    async def assistant(text):
        transcript, action, reply = await text_assistant(text)
        return {'transcription':transcript,'action':action,'audio_wav_b64':base64.b64encode(reply).decode('ascii')}

    return HomeConnector(endpoints,read_snapshot,apply_command,voice,hub_id=hub_id,
                         text_assistant=assistant if text_assistant is not None else None)

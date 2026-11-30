"""Runnable simulator + LAN gateway. Replace callbacks with your actual server.py functions."""
import asyncio, base64, io, math, os, struct, wave
from contextlib import asynccontextmanager
from fastapi import FastAPI
from backend.relay import create_app, Settings
from backend.protocol import DEVICES
from connector.home_connector import HomeConnector, Endpoint

states={key:False for key in DEVICES}; motion=False
async def snapshot():
    return {'status':'online','hub_ip':os.getenv('ESP_IP','192.168.1.100'),
        'sensors':{'temperature':{'value':26.5,'unit':'°C'},'humidity':{'value':62.,'unit':'%'},'gas':{'value':140.,'unit':'ppm','alert':False},'motion':{'detected':motion}},
        'actuators':{key:{'name':name,'type':kind,'state':states[key],'wireless':key=='device2'} for key,(name,kind) in DEVICES.items()}}
async def actuate(device,action):
    states[device]=not states[device] if action=='toggle' else action=='turn_on'
    connector.notify_changed()
async def voice(raw):
    # A demonstration tone, not speech recognition. Does not actuate anything.
    output=io.BytesIO()
    with wave.open(output,'wb') as f:
        f.setparams((1,2,16000,0,'NONE','not compressed'))
        f.writeframes(b''.join(struct.pack('<h',int(2000*math.sin(2*math.pi*440*i/16000))) for i in range(3200)))
    return {'transcription':'Simulator: audio received','action':'No hardware command executed','audio_wav_b64':base64.b64encode(output.getvalue()).decode()}
settings=Settings.env(); lan=Settings(settings.hub_id,os.environ['LAN_HUB_TOKEN'],settings.app_token)
endpoints=[Endpoint(os.getenv('LAN_HUB_URL','ws://127.0.0.1:8001/smarthome/ws/hub'),lan.hub_token)]
if os.getenv('CLOUD_HUB_URL'):endpoints.append(Endpoint(os.environ['CLOUD_HUB_URL'],settings.hub_token))
connector=HomeConnector(endpoints,snapshot,actuate,voice,hub_id=settings.hub_id)
@asynccontextmanager
async def lifespan(app):
    await connector.start()
    try:yield
    finally:await connector.stop()
app=FastAPI(lifespan=lifespan,docs_url=None,redoc_url=None,openapi_url=None)
app.mount('/smarthome',create_app(lan))

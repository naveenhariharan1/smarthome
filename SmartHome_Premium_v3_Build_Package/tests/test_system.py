import asyncio, json, os, socket, subprocess, sys, time, wave, io, base64
from contextlib import contextmanager
import httpx, pytest
from websockets.asyncio.client import connect
from backend.protocol import validate_wav, Snapshot, DEVICES
from backend.relay import Settings
from connector.home_connector import HomeConnector, Endpoint

APP='app_'+ 'a'*40; HUB='hub_'+'b'*40; LAN='lan_'+'c'*40

def wav():
    b=io.BytesIO()
    with wave.open(b,'wb') as w:w.setparams((1,2,16000,0,'NONE',''));w.writeframes(b'\x00\x00'*1600)
    return b.getvalue()
def port():
    with socket.socket() as s:s.bind(('127.0.0.1',0));return s.getsockname()[1]
@contextmanager
def server(module,p,env):
    proc=subprocess.Popen([sys.executable,'-m','uvicorn',module,'--host','127.0.0.1','--port',str(p),'--log-level','warning'],env={**os.environ,**env},stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            if proc.poll() is not None:raise RuntimeError('server exited')
            try:
                httpx.get(f'http://127.0.0.1:{p}/healthz',timeout=.2);break
            except httpx.TransportError:time.sleep(.05)
        else:raise RuntimeError('server not ready')
        yield
    finally:proc.terminate();proc.wait(timeout=10)

def test_contract():
    validate_wav(wav())
    with pytest.raises(ValueError):validate_wav(b'not wav')
    with pytest.raises(ValueError):Settings('x','short','short')

def test_end_to_end():
    cloud,lan=port(),port();env={'APP_TOKEN':APP,'HUB_TOKEN':HUB,'LAN_HUB_TOKEN':LAN,'LAN_HUB_URL':f'ws://127.0.0.1:{lan}/smarthome/ws/hub','CLOUD_HUB_URL':f'ws://127.0.0.1:{cloud}/ws/hub'}
    with server('backend.main:app',cloud,env),server('connector.example_server:app',lan,env):
        asyncio.run(scenario(cloud,lan))

async def scenario(cloud,lan):
    h={'Authorization':'Bearer '+APP}; c=f'http://127.0.0.1:{cloud}';l=f'http://127.0.0.1:{lan}/smarthome'
    async with httpx.AsyncClient() as client:
        assert (await client.get(c+'/state')).status_code==401
        assert (await client.get(c+'/state',headers={'Authorization':'Bearer '+HUB})).status_code==401
        for _ in range(50):
            if (await client.get(c+'/state',headers=h)).json()['online'] and (await client.get(l+'/state',headers=h)).json()['online']:break
            await asyncio.sleep(.1)
        else:pytest.fail('hub not online')
        async with connect(c.replace('http','ws')+'/ws/app',additional_headers=h) as a,connect(l.replace('http','ws')+'/ws/app',additional_headers=h) as b:
            assert json.loads(await a.recv())['online'];assert json.loads(await b.recv())['online']
            async def until(ws,kind,pred=lambda m:True):
                while True:
                    m=json.loads(await asyncio.wait_for(ws.recv(),4))
                    if m['type']==kind and pred(m):return m
            msg={'type':'command','command':{'command_id':'once','target_device':'device2','action':'toggle'}}
            await a.send(json.dumps(msg));assert (await until(a,'command_result'))['ok']
            await until(b,'telemetry',lambda m:m['snapshot']['actuators']['device2']['state'])
            await b.send(json.dumps(msg));assert (await until(b,'command_result'))['ok']
            assert (await client.get(c+'/state',headers=h)).json()['snapshot']['actuators']['device2']['state'] is True
            await a.send(json.dumps({'type':'ping','id':'p'}));assert (await until(a,'pong'))['id']=='p'
            v=await client.post(c+'/voice',headers={**h,'Content-Type':'audio/wav'},content=wav());assert v.status_code==200,v.text
            validate_wav(base64.b64decode(v.json()['audio_wav_b64']),input_audio=False)
            assert (await client.post(c+'/voice',headers={**h,'Content-Type':'audio/wav'},content=b'bad')).status_code==422
        with pytest.raises(Exception):
            async with connect(c.replace('http','ws')+'/ws/hub',additional_headers=h):pass

def test_offline():
    p=port();env={'APP_TOKEN':APP,'HUB_TOKEN':HUB}
    with server('backend.main:app',p,env):
        r=httpx.get(f'http://127.0.0.1:{p}/state',headers={'Authorization':'Bearer '+APP});assert r.json()['online'] is False
        r=httpx.post(f'http://127.0.0.1:{p}/voice',headers={'Authorization':'Bearer '+APP,'Content-Type':'audio/wav'},content=wav());assert r.status_code==503

import asyncio
import base64
import shutil
import time
import httpx
import pytest
from backend.protocol import validate_wav
from edge_ai.intelligence import Intelligence, RulePlanner, CompatibleLLM
from test_edge_ai import Hardware
from test_system import APP, HUB, LAN, port, server


def test_explicit_mixed_actions_and_questions():
    async def run():
        hw = Hardware()
        engine = Intelligence(RulePlanner(), hw)
        result = await engine.execute('Turn on bedroom light and turn off bedroom fan')
        assert set(hw.calls) == {('device1','turn_on'), ('device4','turn_off')}
        assert 'confirmed on' in result and 'confirmed off' in result
        hw.calls.clear()
        for text in ('Turn on bedroom light?', 'Turn on bedroom light and turn off bedroom light',
                     'Turn on bedroom light and turn off the unknown device'):
            await engine.execute(text)
            assert not hw.calls
    asyncio.run(run())


def test_llm_url_restrictions():
    for url in ('http://example.com/v1', 'https://user:pass@example.com/v1', 'https://example.com/v1?q=secret'):
        with pytest.raises(ValueError):
            CompatibleLLM(url, 'model')


@pytest.mark.skipif(not (shutil.which('espeak') or shutil.which('espeak-ng')), reason='local TTS unavailable')
def test_real_simulator_assistant_over_cloud_and_lan():
    cloud, lan = port(), port()
    env = {'APP_TOKEN':APP,'HUB_TOKEN':HUB,'LAN_HUB_TOKEN':LAN,
           'SMART_HOME_SIMULATOR':'1','SIMULATOR_SENSORS':'0','LLM_BASE_URL':'',
           'LAN_HUB_URL':f'ws://127.0.0.1:{lan}/smarthome/ws/hub',
           'CLOUD_HUB_URL':f'ws://127.0.0.1:{cloud}/ws/hub'}
    h = {'Authorization':'Bearer '+APP}
    c = f'http://127.0.0.1:{cloud}'; l = f'http://127.0.0.1:{lan}/smarthome'
    with server('backend.main:app', cloud, env), server('server:app', lan, env), httpx.Client(timeout=45) as client:
        for _ in range(100):
            state = client.get(c+'/state', headers=h).json()
            if state['online'] and client.get(l+'/state',headers=h).json()['online']:
                break
            time.sleep(.1)
        else: pytest.fail('simulated hub did not come online')
        assert state['snapshot']['sensors']['temperature']['value'] is None
        assert state['snapshot']['sensors']['motion']['detected'] is None
        assert client.post(c+'/assistant', json={'text':'Turn everything off'}).status_code == 401
        assert client.post(c+'/assistant', headers=h,json={'text':' '}).status_code == 422
        assert client.post(c+'/assistant', headers=h,json={'text':'x'*9000}).status_code == 413
        r = client.post(c+'/assistant', headers=h, json={'text':'Turn on bedroom light and balcony light'})
        assert r.status_code == 200, r.text
        reply = r.json(); assert 'Bedroom Light confirmed on' in reply['action'] and 'Balcony Light confirmed on' in reply['action']
        audio = base64.b64decode(reply['audio_wav_b64']);validate_wav(audio);assert len(audio)>5000
        r = client.post(l+'/assistant',headers=h,json={'text':'What is the room temperature?'})
        assert r.status_code == 200 and 'unavailable' in r.json()['action'], r.text
        r = client.post(l+'/assistant',headers=h,json={'text':'Turn everything off'})
        assert r.status_code == 200 and r.json()['action'].count('confirmed off') == 5
        for url in (c,l):
            assert all(v['state'] is False for v in client.get(url+'/state',headers=h).json()['snapshot']['actuators'].values())

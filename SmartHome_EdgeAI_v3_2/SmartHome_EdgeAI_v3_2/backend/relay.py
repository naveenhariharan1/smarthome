from __future__ import annotations
import asyncio, base64, hmac, json, os, time, uuid
from dataclasses import dataclass, field
from contextlib import suppress
from fastapi import FastAPI, WebSocket, WebSocketDisconnect, Request, HTTPException
from pydantic import ValidationError
from .protocol import Command, Snapshot, VoiceResult, TextRequest, MAX_WAV, MAX_WS, validate_wav

@dataclass(frozen=True)
class Settings:
    hub_id: str
    hub_token: str
    app_token: str
    def __post_init__(self):
        if min(len(self.hub_token),len(self.app_token))<32 or self.hub_token==self.app_token:
            raise ValueError('use two distinct random tokens of at least 32 characters')
    @classmethod
    def env(cls):
        return cls(os.getenv('HUB_ID','home_hub_01'),os.environ['HUB_TOKEN'],os.environ['APP_TOKEN'])

@dataclass(eq=False)
class Peer:
    ws: WebSocket
    queue: asyncio.Queue = field(default_factory=lambda: asyncio.Queue(32))
    def put(self,msg):
        try: self.queue.put_nowait(msg); return True
        except asyncio.QueueFull: return False
    async def writer(self):
        while True: await asyncio.wait_for(self.ws.send_json(await self.queue.get()),5)

class Relay:
    def __init__(self,settings):
        self.settings=settings; self.hub=None; self.apps=set(); self.snapshot=None; self.last_seen=0.; self.pending={}; self.rev=0; self.epoch=uuid.uuid4().hex
    def authorized(self,headers,role):
        token=self.settings.hub_token if role=='hub' else self.settings.app_token
        return hmac.compare_digest(headers.get('authorization','').encode(),('Bearer '+token).encode())
    def ready(self): return self.hub is not None and self.snapshot is not None and self.snapshot['status']=='online' and time.monotonic()-self.last_seen<25
    def state(self):
        online=self.ready(); snap=dict(self.snapshot) if self.snapshot else None
        if snap is not None: snap['status']='online' if online else 'offline'
        return {'type':'telemetry','online':online,'snapshot':snap,'revision':self.rev,'epoch':self.epoch}
    def broadcast(self,msg):
        for p in tuple(self.apps):
            if not p.put(msg): self.apps.discard(p); asyncio.create_task(self.close(p,1013))
    async def close(self,p,code=1001):
        with suppress(Exception): await p.ws.close(code=code)
    def update(self,snapshot):
        if snapshot.hub_id!=self.settings.hub_id: raise ValueError('hub_id mismatch')
        self.snapshot=snapshot.model_dump(); self.last_seen=time.monotonic(); self.rev+=1; self.broadcast(self.state())
    def hub_down(self,p):
        if self.hub is not p:return
        self.hub=None; self.rev+=1; self.broadcast(self.state())
        for fut in tuple(self.pending.values()):
            if not fut.done(): fut.set_result({'ok':False,'error':'hub disconnected; outcome unknown'})
    async def request(self,kind,payload,timeout):
        if not self.ready(): return {'ok':False,'error':'hub offline'}
        if len(self.pending)>=16: return {'ok':False,'error':'hub busy'}
        request_id=uuid.uuid4().hex; fut=asyncio.get_running_loop().create_future(); self.pending[request_id]=fut
        try:
            if not self.hub.put({'type':kind,'request_id':request_id,'expires_at':time.time()+timeout,**payload}):return {'ok':False,'error':'hub busy'}
            return await asyncio.wait_for(fut,timeout)
        except TimeoutError:return {'ok':False,'error':'request timed out; outcome unknown'}
        finally:self.pending.pop(request_id,None)

def create_app(settings: Settings | None=None):
    r=Relay(settings or Settings.env()); app=FastAPI(title='SmartHome relay',docs_url=None,redoc_url=None,openapi_url=None); app.state.relay=r
    @app.get('/healthz')
    async def health():return {'ok':True}
    @app.get('/state')
    async def state(req:Request):
        if not r.authorized(req.headers,'app'):raise HTTPException(401,'Unauthorized')
        return r.state()
    @app.post('/voice')
    async def voice(req:Request):
        if not r.authorized(req.headers,'app'):raise HTTPException(401,'Unauthorized')
        if req.headers.get('content-type','').split(';')[0]!='audio/wav':raise HTTPException(415,'Expected audio/wav')
        raw=bytearray()
        async for chunk in req.stream():
            if len(raw)+len(chunk)>MAX_WAV:raise HTTPException(413,'Audio too large')
            raw.extend(chunk)
        try:validate_wav(bytes(raw))
        except ValueError as e:raise HTTPException(422,str(e))
        result=await r.request('voice',{'audio_wav_b64':base64.b64encode(raw).decode()},65)
        if not result['ok']:raise HTTPException(503,result['error'])
        return result['result']
    @app.post('/assistant')
    async def assistant(req: Request):
        if not r.authorized(req.headers, 'app'): raise HTTPException(401, 'Unauthorized')
        if req.headers.get('content-type', '').split(';')[0] != 'application/json':
            raise HTTPException(415, 'Expected application/json')
        raw = bytearray()
        async for chunk in req.stream():
            if len(raw) + len(chunk) > 8192: raise HTTPException(413, 'Text too large')
            raw.extend(chunk)
        try:
            item = TextRequest.model_validate_json(raw)
        except (ValueError, TypeError):
            raise HTTPException(422, 'Invalid assistant request')
        result = await r.request('assistant', {'text': item.text}, 40)
        if not result['ok']: raise HTTPException(503, result['error'])
        if 'result' not in result: raise HTTPException(502, 'Invalid assistant reply')
        return result['result']
    @app.websocket('/ws/{role}')
    async def ws(socket:WebSocket,role:str):
        if role not in ('hub','app') or not r.authorized(socket.headers,role):await socket.close(code=1008);return
        if role=='app' and len(r.apps)>=16:await socket.close(code=1013);return
        await socket.accept(); p=Peer(socket)
        if role=='hub':
            old=r.hub
            if old is not None:r.hub_down(old)
            r.hub=p; r.snapshot=None
            if old is not None:asyncio.create_task(r.close(old))
        else:r.apps.add(p);p.put(r.state())
        writer=asyncio.create_task(p.writer()); jobs=set()
        async def command(cmd):
            result=await r.request('command',{'command':cmd.model_dump()},12)
            if not p.put({'type':'command_result','command_id':cmd.command_id,**result}):await r.close(p,1013)
        async def reader():
            while True:
                raw=await asyncio.wait_for(socket.receive_text(),25 if role=='hub' else 45)
                if len(raw)>MAX_WS:raise ValueError('message too large')
                msg=json.loads(raw); kind=msg.get('type')
                if role=='hub':
                    if r.hub is not p:return
                    if kind=='telemetry':r.update(Snapshot.model_validate(msg['snapshot']))
                    elif kind=='result':
                        fut=r.pending.get(msg.get('request_id'))
                        if not fut or fut.done():continue
                        if msg.get('snapshot') is not None:r.update(Snapshot.model_validate(msg['snapshot']))
                        if msg.get('ok') is True:
                            result={'ok':True}
                            if 'result' in msg:result['result']=VoiceResult.model_validate(msg['result']).model_dump()
                        else:result={'ok':False,'error':str(msg.get('error','hardware error'))[:300]}
                        fut.set_result(result)
                    else:raise ValueError('unknown hub message')
                elif kind=='ping':
                    if not p.put({'type':'pong','id':msg.get('id'),'online':r.ready()}):return
                elif kind=='command':
                    cmd=Command.model_validate(msg['command'])
                    if len(jobs)>=5:p.put({'type':'command_result','command_id':cmd.command_id,'ok':False,'error':'too many commands'});continue
                    job=asyncio.create_task(command(cmd));jobs.add(job);job.add_done_callback(jobs.discard)
                else:raise ValueError('unknown app message')
        read=asyncio.create_task(reader())
        try:
            done,_=await asyncio.wait([read,writer],return_when=asyncio.FIRST_COMPLETED)
            for task in done:task.result()
        except (WebSocketDisconnect,TimeoutError,ValueError,KeyError,TypeError,AttributeError,RuntimeError,ValidationError):pass
        finally:
            for task in [read,writer,*jobs]:task.cancel()
            await asyncio.gather(read,writer,*jobs,return_exceptions=True)
            if role=='hub':r.hub_down(p)
            else:r.apps.discard(p)
            await r.close(p)
    return app

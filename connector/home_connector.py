"""Async bridge: callbacks are the only hardware-specific integration surface."""
from __future__ import annotations
import asyncio, base64, json, logging, random, time
from collections import OrderedDict
from dataclasses import dataclass
from typing import Awaitable, Callable
from websockets.asyncio.client import connect
from backend.protocol import Snapshot, Command, VoiceResult, TextRequest, MAX_WS, validate_wav

log=logging.getLogger(__name__)
@dataclass(frozen=True)
class Endpoint:
    url: str  # full ws(s)://.../ws/hub, including mount prefix
    token: str
    def __post_init__(self):
        if not self.url.startswith(('wss://','ws://127.0.0.1:','ws://localhost:')):
            raise ValueError('hub connection must use WSS except loopback')
        if len(self.token)<32:raise ValueError('weak hub token')

@dataclass(eq=False)
class Session:
    queue: asyncio.Queue
    failed: asyncio.Event
    def put(self,msg):
        try:self.queue.put_nowait(msg)
        except asyncio.QueueFull:self.failed.set()

class HomeConnector:
    def __init__(self, endpoints: list[Endpoint], snapshot: Callable[[], Awaitable[dict]],
                 actuate: Callable[[str,str], Awaitable[None]],
                 voice: Callable[[bytes], Awaitable[dict]], *, hub_id='home_hub_01', text_assistant=None):
        self.endpoints=endpoints; self.snapshot_cb=snapshot; self.actuate_cb=actuate; self.voice_cb=voice; self.hub_id=hub_id; self.text_assistant=text_assistant
        self.sessions=set(); self.tasks=[]; self.loop=None; self.changed=asyncio.Event(); self.publish_lock=asyncio.Lock(); self.control_lock=asyncio.Lock(); self.voice_lock=asyncio.Lock(); self.cache=OrderedDict(); self.jobs=set(); self.stopping=False
    async def start(self):
        if self.tasks:return
        self.loop=asyncio.get_running_loop();self.stopping=False
        self.tasks=[asyncio.create_task(self._telemetry()),*[asyncio.create_task(self._link(ep)) for ep in self.endpoints]]
    async def stop(self):
        self.stopping=True
        for t in [*self.tasks,*self.jobs]:t.cancel()
        await asyncio.gather(*self.tasks,*self.jobs,return_exceptions=True)
        self.tasks.clear();self.loop=None
    def notify_changed(self):
        """Call after confirmed hardware/sensor/voice changes; safe from a worker thread."""
        if self.loop and not self.stopping:
            try:self.loop.call_soon_threadsafe(self.changed.set)
            except RuntimeError:pass
    async def _publish(self):
        async with self.publish_lock:
            raw=await asyncio.wait_for(self.snapshot_cb(),3)
            snap=Snapshot.model_validate({**raw,'hub_id':self.hub_id,'timestamp':time.time()}).model_dump()
            for session in tuple(self.sessions):session.put({'type':'telemetry','snapshot':snap})
    async def _telemetry(self):
        while True:
            try:await asyncio.wait_for(self.changed.wait(),10)
            except TimeoutError:pass
            self.changed.clear()
            try:await self._publish()
            except Exception:log.warning('Snapshot unavailable; check hardware adapter')
    async def _link(self,ep):
        delay=1
        while True:
            started=time.monotonic()
            try:
                async with connect(ep.url,additional_headers={'Authorization':'Bearer '+ep.token},max_size=MAX_WS,ping_interval=15,ping_timeout=10,open_timeout=8,close_timeout=2,compression=None) as ws:
                    s=Session(asyncio.Queue(32),asyncio.Event());self.sessions.add(s)
                    async def writer():
                        while True:await asyncio.wait_for(ws.send(json.dumps(await s.queue.get(),allow_nan=False)),5)
                    async def reader():
                        async for raw in ws:
                            msg=json.loads(raw)
                            if len(self.jobs)>=16:s.put({'type':'result','request_id':msg.get('request_id'),'ok':False,'error':'connector busy'});continue
                            task=asyncio.create_task(self._execute(s,msg));self.jobs.add(task);task.add_done_callback(self.jobs.discard)
                    tasks=[asyncio.create_task(writer()),asyncio.create_task(reader()),asyncio.create_task(s.failed.wait())]
                    try:
                        self.changed.set()
                        done,_=await asyncio.wait(tasks,return_when=asyncio.FIRST_COMPLETED)
                        for t in done:t.result()
                    finally:
                        self.sessions.discard(s)
                        for t in tasks:t.cancel()
                        await asyncio.gather(*tasks,return_exceptions=True)
            except asyncio.CancelledError:raise
            except Exception as e:log.warning('Relay link unavailable (%s)',type(e).__name__)
            if time.monotonic()-started>30:delay=1
            await asyncio.sleep(delay+random.random());delay=min(delay*2,30)
    async def _execute(self,s,msg):
        rid=msg.get('request_id'); response={'type':'result','request_id':rid,'ok':False}
        try:
            if float(msg.get('expires_at',0))<=time.time():raise ValueError('expired request')
            if msg['type']=='command':
                cmd=Command.model_validate(msg['command']);fingerprint=(cmd.target_device,cmd.action)
                async with self.control_lock:
                    previous=self.cache.get(cmd.command_id)
                    if previous:
                        if previous[0]!=fingerprint:raise ValueError('command ID reused with different payload')
                        response.update(previous[1])
                    else:
                        if float(msg['expires_at'])<=time.time()+6:raise ValueError('insufficient time for actuation')
                        # Cache failure too: never automatically replay an ambiguous toggle.
                        outcome={'ok':False,'error':'hardware command failed; outcome unknown'}
                        try:
                            await asyncio.wait_for(self.actuate_cb(cmd.target_device,cmd.action),6)
                            outcome={'ok':True}
                        except Exception:log.warning('Actuation failed; inspect hardware')
                        finally:
                            self.cache[cmd.command_id]=(fingerprint,outcome);self.cache.move_to_end(cmd.command_id)
                            while len(self.cache)>2048:self.cache.popitem(last=False)
                        response.update(outcome)
            elif msg['type']=='assistant':
                if self.text_assistant is None or self.voice_lock.locked():raise ValueError('assistant unavailable or busy')
                async with self.voice_lock:
                    text=TextRequest.model_validate({'text':msg['text']}).text
                    result=await asyncio.wait_for(self.text_assistant(text),34)
                    response.update(ok=True,result=VoiceResult.model_validate(result).model_dump())
            elif msg['type']=='voice':
                if self.voice_lock.locked():raise ValueError('voice processor busy')
                async with self.voice_lock:
                    raw=base64.b64decode(msg['audio_wav_b64'],validate=True);validate_wav(raw)
                    result=await asyncio.wait_for(self.voice_cb(raw),55)
                    response.update(ok=True,result=VoiceResult.model_validate(result).model_dump())
            else:raise ValueError('unknown request')
        except Exception:response.update(ok=False,error='request rejected or hardware unavailable')
        # Broadcast authoritative state before ack, including on failure.
        try:await self._publish()
        except Exception:response.update(ok=False,error='state refresh failed; outcome unknown')
        s.put(response)

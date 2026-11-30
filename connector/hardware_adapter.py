"""Hardware boundary for the existing server.py. No invented S3 transport.
C3 uses the supplied paths; HTTP verb and status JSON path are configurable.
"""
from __future__ import annotations
import asyncio
import copy
import logging
import time
from contextlib import suppress
import httpx
from backend.protocol import DEVICES, Snapshot
from connector.integration_example import install_bridge

log = logging.getLogger(__name__)


def unknown_snapshot():
    return {'status':'offline','hub_ip':None,
            'sensors':{'temperature':{'value':None,'unit':'°C'},
                       'humidity':{'value':None,'unit':'%'},
                       'gas':{'value':None,'unit':'ppm','alert':False},
                       'motion':{'detected':None}},
            'actuators':{key:{'name':name,'type':kind,'state':None,'wireless':key=='device2'}
                         for key,(name,kind) in DEVICES.items()}}


class BalconyNode:
    """Only talks to a configured LAN node. No redirects or environment proxy."""
    def __init__(self, *, base='http://balconylight.local', command_method='GET',
                 state_path='state', transport=None):
        if command_method not in ('GET','POST','PUT'):
            raise ValueError('Unsupported C3 command method')
        self.method=command_method; self.path=state_path.split('.')
        self.client=httpx.AsyncClient(base_url=base,timeout=1.2,follow_redirects=False,
                                      trust_env=False,transport=transport)
        self.state=None; self.lock=asyncio.Lock()

    async def _read(self):
        result=await self.client.get('/status'); result.raise_for_status()
        value=result.json()
        for key in self.path:value=value[key]
        if type(value) is bool:return value
        if isinstance(value,str) and value.lower() in ('on','off'):
            return value.lower()=='on'
        raise ValueError('Unrecognized C3 status; configure the actual JSON path')

    async def poll(self):
        async with self.lock:
            try:self.state=await self._read()
            except Exception:self.state=None
            return self.state

    async def actuate(self, action):
        async with self.lock:
            self.state=None
            try:
                if action=='toggle':desired=not await self._read()
                elif action in ('turn_on','turn_off'):desired=action=='turn_on'
                else:raise ValueError('invalid action')
                r=await self.client.request(self.method,'/balcony/on' if desired else '/balcony/off')
                r.raise_for_status()
                self.state=await self._read()
                if self.state is not desired:raise RuntimeError('C3 did not confirm requested state')
            except Exception:
                self.state=None
                raise

    async def close(self):await self.client.aclose()


class HardwareAdapter:
    """Supply asynchronous S3 cache reader and confirmed S3 command handler.
    C3 polling is separate from fast S3 updates. The voice callback stays yours.
    """
    def __init__(self, read_s3_snapshot, apply_s3_command, balcony, *, poll_interval=1.0):
        self.read_s3=read_s3_snapshot;self.apply_s3=apply_s3_command
        self.balcony=balcony;self.poll_interval=poll_interval
        self.bridge=None;self.poll_task=None
        self.wired_lock=asyncio.Lock(); self.voice_state="idle"

    async def snapshot(self):
        try:
            raw=await asyncio.wait_for(self.read_s3(),1.0)
            data=copy.deepcopy(raw)
            # C3 is independently authoritative; never turn a failed status read into OFF.
            data['voice_state']=self.voice_state
            data['actuators']['device2']={'name':'Balcony Light','type':'light','state':self.balcony.state,'wireless':True}
            # Validate all S3 fields and normalise optional fields before publication.
            return Snapshot.model_validate({**data,'hub_id':'validation','timestamp':time.time()}).model_dump(exclude={'hub_id','timestamp'})
        except Exception:
            log.warning('S3 snapshot missing or invalid; publishing unknown/offline')
            data=unknown_snapshot()
            data['voice_state']=self.voice_state
            data['actuators']['device2']['state']=self.balcony.state
            return data

    async def actuate(self, device, action):
        if device not in DEVICES:raise ValueError('invalid device')
        if device=='device2':
            try:await self.balcony.actuate(action)
            finally:self.notify_changed()
            return
        async with self.wired_lock:
            await self._actuate_wired(device, action)

    async def _actuate_wired(self, device, action):
        before=await self.snapshot()
        if before['status']!='online':raise RuntimeError('S3 unavailable')
        prior=before['actuators'][device]['state']
        if action=='toggle':
            if prior is None:raise RuntimeError('Unknown S3 state; toggle rejected')
            desired=not prior
        elif action in ('turn_on','turn_off'):desired=action=='turn_on'
        else:raise ValueError('invalid action')
        try:
            await self.apply_s3(device,'turn_on' if desired else 'turn_off')
            confirmed=await self.snapshot()
            if confirmed['status']!='online' or confirmed['actuators'][device]['state'] is not desired:
                raise RuntimeError('S3 did not confirm requested state')
        finally:self.notify_changed()

    def set_voice_state(self, state):
        if state not in ("idle", "listening", "recording", "processing", "executing", "speaking"):
            raise ValueError("Invalid voice state")
        self.voice_state=state
        self.notify_changed()

    def notify_changed(self):
        if self.bridge:self.bridge.notify_changed()

    async def _poll(self):
        while True:
            old=self.balcony.state
            await self.balcony.poll()
            if old is not self.balcony.state:self.notify_changed()
            await asyncio.sleep(self.poll_interval)

    async def start(self):
        if self.poll_task:return
        await self.bridge.start()
        self.poll_task=asyncio.create_task(self._poll())

    async def stop(self):
        if self.poll_task:
            self.poll_task.cancel()
            with suppress(asyncio.CancelledError):await self.poll_task
            self.poll_task=None
        await self.bridge.stop()
        await self.balcony.close()


def install_hardware_bridge(app, read_s3_snapshot, apply_s3_command,
                            recognize_execute_speak, *, balcony=None):
    """Mount /smarthome; call returned adapter.start/stop in existing lifespan."""
    adapter=HardwareAdapter(read_s3_snapshot,apply_s3_command,balcony or BalconyNode())
    adapter.bridge=install_bridge(app,adapter.snapshot,adapter.actuate,recognize_execute_speak)
    return adapter

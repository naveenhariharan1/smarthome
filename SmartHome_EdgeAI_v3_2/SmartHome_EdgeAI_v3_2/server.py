"""Runnable local Edge-AI server (explicit SIMULATION only).

Real hardware: install_edge_system into your existing server.py, as described
in EDGE_AI_INTEGRATION.md. The S3 wire/API protocol was not supplied.
"""
import os
from contextlib import asynccontextmanager

import httpx
from fastapi import FastAPI

from backend.protocol import DEVICES
from connector.hardware_adapter import BalconyNode
from edge_ai.integration import install_edge_system

if os.getenv('SMART_HOME_SIMULATOR') != '1':
    raise RuntimeError('Set SMART_HOME_SIMULATOR=1 for simulation or integrate real hardware callbacks.')

states = {device: False for device in DEVICES}
sensors_connected = os.getenv('SIMULATOR_SENSORS') == '1'


async def read_s3_snapshot():
    return {
        'status': 'online', 'hub_ip': None, 'firmware_version': 'SIMULATOR',
        'sensors': {'temperature': {'value': 26.5 if sensors_connected else None, 'unit': '°C'},
                    'humidity': {'value': 62. if sensors_connected else None, 'unit': '%'},
                    'gas': {'value': 140. if sensors_connected else None, 'unit': 'ppm', 'alert': False},
                    'motion': {'detected': False if sensors_connected else None}},
        'actuators': {d: {'name': n, 'type': t, 'state': states[d], 'wireless': d == 'device2'}
                      for d, (n, t) in DEVICES.items()},
    }


async def apply_s3_command(device, action):
    states[device] = action == 'turn_on'
    system.notify_changed()


async def fake_balcony(request):
    if request.url.path == '/status':
        return httpx.Response(200, json={'state': states['device2']})
    if request.url.path in ('/balcony/on', '/balcony/off'):
        states['device2'] = request.url.path.endswith('/on')
        return httpx.Response(200)
    return httpx.Response(404)


@asynccontextmanager
async def lifespan(app):
    await system.start()
    try:
        yield
    finally:
        await system.stop()


app = FastAPI(lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)
@app.get('/healthz')
async def health():
    return {'ok': True, 'mode': 'simulation'}

system = install_edge_system(app, read_s3_snapshot, apply_s3_command,
                             balcony=BalconyNode(transport=httpx.MockTransport(fake_balcony)))

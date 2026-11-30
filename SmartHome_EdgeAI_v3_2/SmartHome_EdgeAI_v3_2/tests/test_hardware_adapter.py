import asyncio
import httpx
import pytest
from connector.hardware_adapter import BalconyNode, HardwareAdapter, unknown_snapshot


def test_c3_confirmation_and_unknown():
    async def scenario():
        state=False; fail=False; commands=[]
        async def handler(request):
            nonlocal state
            if fail:return httpx.Response(503)
            if request.url.path=='/status':return httpx.Response(200,json={'relay':{'on':state}})
            commands.append((request.method,request.url.path))
            state=request.url.path.endswith('/on')
            return httpx.Response(200)
        node=BalconyNode(command_method='POST',state_path='relay.on',transport=httpx.MockTransport(handler))
        try:
            assert await node.poll() is False
            await node.actuate('turn_on');assert node.state is True
            await node.actuate('toggle');assert node.state is False
            assert commands==[('POST','/balcony/on'),('POST','/balcony/off')]
            fail=True;assert await node.poll() is None
            with pytest.raises(httpx.HTTPStatusError):await node.actuate('turn_on')
            assert node.state is None
        finally:await node.close()
    asyncio.run(scenario())


def test_s3_confirmation_and_offline():
    async def scenario():
        data=unknown_snapshot();data['status']='online';data['actuators']['device1']['state']=False
        fail=False; commands=[]
        async def read():
            if fail:raise RuntimeError('disconnected')
            return data
        async def apply(device,action):
            commands.append((device,action));data['actuators'][device]['state']=action=='turn_on'
        node=BalconyNode(transport=httpx.MockTransport(lambda r:httpx.Response(200,json={'state':True})))
        adapter=HardwareAdapter(read,apply,node)
        try:
            await node.poll();assert (await adapter.snapshot())['actuators']['device2']['state'] is True
            await adapter.actuate('device1','toggle');assert commands==[('device1','turn_on')]
            assert (await adapter.snapshot())['actuators']['device1']['state'] is True
            with pytest.raises(RuntimeError):await adapter.actuate('device3','toggle')
            fail=True;snap=await adapter.snapshot();assert snap['status']=='offline';assert snap['sensors']['gas']['value'] is None
            with pytest.raises(RuntimeError):await adapter.actuate('device1','turn_off')
        finally:await node.close()
    asyncio.run(scenario())

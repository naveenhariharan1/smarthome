"""Local mobile API under /smarthome matching the deployed Render Cloud Relay contract."""
from __future__ import annotations

import asyncio
import hmac
import json
import logging
import time
import uuid
from contextlib import suppress
from dataclasses import dataclass, field
from typing import Any, Awaitable, Callable

from fastapi import APIRouter, HTTPException, Request, WebSocket, WebSocketDisconnect
from pydantic import ValidationError

from hardware_controller import HardwareController
from protocol import Command, MAX_WAV, TextRequest, VoiceResult, validate_wav

logger = logging.getLogger("SmartHomeLocalAppGateway")


@dataclass(eq=False)
class _AppPeer:
    ws: WebSocket
    queue: asyncio.Queue = field(default_factory=lambda: asyncio.Queue(32))

    def put(self, msg: dict[str, Any]) -> bool:
        try:
            self.queue.put_nowait(msg)
            return True
        except asyncio.QueueFull:
            return False

    async def writer(self) -> None:
        while True:
            msg = await self.queue.get()
            await asyncio.wait_for(self.ws.send_json(msg), timeout=5.0)


class LocalAppGateway:
    """Exposes /smarthome/{healthz,state,voice,assistant,ws/app} authenticated by APP_TOKEN."""

    def __init__(
        self,
        app_token: str,
        controller: HardwareController,
        voice_cb: Callable[[bytes], Awaitable[dict[str, Any]]],
        assistant_cb: Callable[[str], Awaitable[dict[str, Any]]],
    ) -> None:
        self.app_token = app_token.strip()
        self.controller = controller
        self.voice_cb = voice_cb
        self.assistant_cb = assistant_cb
        self._peers: set[_AppPeer] = set()
        self._rev = 0
        self._epoch = uuid.uuid4().hex
        self._voice_lock = asyncio.Lock()

    def _authorized(self, headers: Any) -> bool:
        if not self.app_token:
            return False
        auth = headers.get("authorization", "")
        expected = f"Bearer {self.app_token}"
        return hmac.compare_digest(auth.encode(), expected.encode())

    async def build_telemetry_envelope(self) -> dict[str, Any]:
        snap = await self.controller.build_snapshot()
        return {
            "type": "telemetry",
            "online": True,
            "snapshot": snap,
            "revision": self._rev,
            "epoch": self._epoch,
        }

    async def broadcast_state(self) -> None:
        self._rev += 1
        if not self._peers:
            return
        env = await self.build_telemetry_envelope()
        for p in tuple(self._peers):
            if not p.put(env):
                self._peers.discard(p)
                with suppress(Exception):
                    await p.ws.close(code=1013)

    def create_router(self) -> APIRouter:
        router = APIRouter(prefix="/smarthome")

        @router.get("/healthz")
        async def healthz() -> dict[str, bool]:
            return {"ok": True}

        @router.get("/state")
        async def get_state(req: Request) -> dict[str, Any]:
            if not self._authorized(req.headers):
                raise HTTPException(status_code=401, detail="Unauthorized")
            return await self.build_telemetry_envelope()

        @router.post("/voice")
        async def post_voice(req: Request) -> dict[str, Any]:
            if not self._authorized(req.headers):
                raise HTTPException(status_code=401, detail="Unauthorized")
            if req.headers.get("content-type", "").split(";")[0] != "audio/wav":
                raise HTTPException(status_code=415, detail="Expected audio/wav")
            raw = bytearray()
            async for chunk in req.stream():
                if len(raw) + len(chunk) > MAX_WAV:
                    raise HTTPException(status_code=413, detail="Audio too large")
                raw.extend(chunk)
            try:
                validate_wav(bytes(raw), input_audio=True)
            except ValueError as e:
                raise HTTPException(status_code=422, detail=str(e))
            if self._voice_lock.locked():
                raise HTTPException(status_code=503, detail="Voice processor busy")
            async with self._voice_lock:
                res = await asyncio.wait_for(self.voice_cb(bytes(raw)), timeout=65.0)
                validated = VoiceResult.model_validate(res).model_dump()
                await self.broadcast_state()
                return validated

        @router.post("/assistant")
        async def post_assistant(req: Request) -> dict[str, Any]:
            if not self._authorized(req.headers):
                raise HTTPException(status_code=401, detail="Unauthorized")
            if req.headers.get("content-type", "").split(";")[0] != "application/json":
                raise HTTPException(status_code=415, detail="Expected application/json")
            try:
                body = await req.json()
                parsed = TextRequest.model_validate(body)
            except (json.JSONDecodeError, ValidationError) as e:
                raise HTTPException(status_code=422, detail=str(e))
            if self._voice_lock.locked():
                raise HTTPException(status_code=503, detail="Voice processor busy")
            async with self._voice_lock:
                res = await asyncio.wait_for(self.assistant_cb(parsed.text), timeout=25.0)
                validated = VoiceResult.model_validate(res).model_dump()
                await self.broadcast_state()
                return validated

        @router.websocket("/ws/app")
        async def ws_app(ws: WebSocket) -> None:
            if not self._authorized(ws.headers):
                await ws.close(code=1008)
                return
            await ws.accept()
            peer = _AppPeer(ws)
            self._peers.add(peer)
            peer.put(await self.build_telemetry_envelope())
            writer_task = asyncio.create_task(peer.writer())
            try:
                while True:
                    raw = await ws.receive_text()
                    try:
                        cmd = Command.model_validate_json(raw)
                    except ValidationError:
                        peer.put({"type": "result", "command_id": "", "ok": False, "error": "Invalid command"})
                        continue
                    outcome = await self.controller.execute_command(cmd, expires_at=time.time() + 12.0)
                    await self.broadcast_state()
                    res_msg: dict[str, Any] = {
                        "type": "result",
                        "command_id": cmd.command_id,
                        "ok": bool(outcome.get("ok")),
                    }
                    if not outcome.get("ok"):
                        res_msg["error"] = outcome.get("error") or "Execution failed"
                    peer.put(res_msg)
            except WebSocketDisconnect:
                pass
            finally:
                self._peers.discard(peer)
                writer_task.cancel()
                with suppress(asyncio.CancelledError, Exception):
                    await writer_task

        return router

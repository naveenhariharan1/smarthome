"""Outbound TLS WebSocket connector to the deployed Render Cloud Relay."""
from __future__ import annotations

import asyncio
import base64
import json
import logging
import random
import ssl
import time
from typing import Any, Awaitable, Callable

from websockets.asyncio.client import connect

from hardware_controller import HardwareController
from protocol import Command, MAX_WS, VoiceResult, validate_wav

logger = logging.getLogger("SmartHomeCloudConnector")


class CloudConnector:
    """Maintains an outbound WSS connection to wss://smarthome-relay.onrender.com/ws/hub."""

    def __init__(
        self,
        url: str,
        hub_token: str,
        controller: HardwareController,
        voice_cb: Callable[[bytes], Awaitable[dict[str, Any]]],
        assistant_cb: Callable[[str], Awaitable[dict[str, Any]]],
        *,
        telemetry_interval: float = 10.0,
        allow_insecure_loopback: bool = True,
    ) -> None:
        self.url = url.strip()
        self.hub_token = hub_token.strip()
        self.controller = controller
        self.voice_cb = voice_cb
        self.assistant_cb = assistant_cb
        self.telemetry_interval = telemetry_interval

        if self.url and not self.url.startswith("wss://"):
            if not (allow_insecure_loopback and self.url.startswith(("ws://127.0.0.1:", "ws://localhost:"))):
                raise ValueError("Cloud relay URL must use wss:// (except local loopback tests)")

        self._loop: asyncio.AbstractEventLoop | None = None
        self._changed = asyncio.Event()
        self._publish_lock = asyncio.Lock()
        self._voice_lock = asyncio.Lock()
        self._tasks: list[asyncio.Task] = []
        self._jobs: set[asyncio.Task] = set()
        self._queue: asyncio.Queue[dict[str, Any]] | None = None
        self._failed: asyncio.Event | None = None
        self._stopping = False
        self.connected = False

    async def start(self) -> None:
        if not self.url or not self.hub_token:
            logger.warning("[CLOUD] CLOUD_HUB_URL or HUB_TOKEN missing; outbound cloud connector disabled.")
            return
        if self._tasks:
            return
        self._loop = asyncio.get_running_loop()
        self._stopping = False
        self._tasks = [
            asyncio.create_task(self._telemetry_loop()),
            asyncio.create_task(self._link_loop()),
        ]

    async def stop(self) -> None:
        self._stopping = True
        for t in [*self._tasks, *self._jobs]:
            t.cancel()
        await asyncio.gather(*self._tasks, *self._jobs, return_exceptions=True)
        self._tasks.clear()
        self._jobs.clear()
        self.connected = False
        self._loop = None

    def notify_changed(self) -> None:
        if self._loop and not self._stopping:
            try:
                self._loop.call_soon_threadsafe(self._changed.set)
            except RuntimeError:
                pass

    def _enqueue(self, msg: dict[str, Any]) -> None:
        if self._queue is None or self._failed is None:
            return
        try:
            self._queue.put_nowait(msg)
        except asyncio.QueueFull:
            self._failed.set()

    async def _publish_snapshot(self) -> None:
        if not self.connected:
            return
        async with self._publish_lock:
            snap = await self.controller.build_snapshot()
            self._enqueue({"type": "telemetry", "snapshot": snap})

    async def _telemetry_loop(self) -> None:
        while not self._stopping:
            try:
                await asyncio.wait_for(self._changed.wait(), timeout=self.telemetry_interval)
            except TimeoutError:
                pass
            self._changed.clear()
            if self.connected:
                try:
                    await self._publish_snapshot()
                except Exception as e:
                    logger.warning(f"[CLOUD] Snapshot publish failed: {e}")

    async def _link_loop(self) -> None:
        delay = 1.0
        ssl_ctx = ssl.create_default_context() if self.url.startswith("wss://") else None
        while not self._stopping:
            started = time.monotonic()
            try:
                async with connect(
                    self.url,
                    additional_headers={"Authorization": f"Bearer {self.hub_token}"},
                    ssl=ssl_ctx,
                    max_size=MAX_WS,
                    ping_interval=15,
                    ping_timeout=10,
                    open_timeout=10,
                    close_timeout=2,
                    compression=None,
                ) as ws:
                    self._queue = asyncio.Queue(32)
                    self._failed = asyncio.Event()
                    self.connected = True
                    logger.info(f"[CLOUD] Connected to {self.url}")

                    async def writer() -> None:
                        assert self._queue is not None
                        while True:
                            msg = await self._queue.get()
                            await asyncio.wait_for(ws.send(json.dumps(msg, allow_nan=False)), timeout=5.0)

                    async def reader() -> None:
                        async for raw in ws:
                            msg = json.loads(raw)
                            if len(self._jobs) >= 16:
                                self._enqueue({
                                    "type": "result",
                                    "request_id": msg.get("request_id"),
                                    "ok": False,
                                    "error": "Hub busy",
                                })
                                continue
                            task = asyncio.create_task(self._execute(msg))
                            self._jobs.add(task)
                            task.add_done_callback(self._jobs.discard)

                    # Publish a complete snapshot immediately after connecting.
                    await self._publish_snapshot()

                    tasks = [
                        asyncio.create_task(writer()),
                        asyncio.create_task(reader()),
                        asyncio.create_task(self._failed.wait()),
                    ]
                    try:
                        done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
                        for t in done:
                            t.result()
                    finally:
                        self.connected = False
                        self._queue = None
                        self._failed = None
                        for t in tasks:
                            t.cancel()
                        await asyncio.gather(*tasks, return_exceptions=True)
            except asyncio.CancelledError:
                raise
            except Exception as e:
                self.connected = False
                logger.warning(f"[CLOUD] Relay link unavailable ({type(e).__name__}: {e})")

            if time.monotonic() - started > 30.0:
                delay = 1.0
            await asyncio.sleep(delay + random.random())
            delay = min(delay * 2.0, 30.0)

    async def _execute(self, msg: dict[str, Any]) -> None:
        rid = msg.get("request_id")
        response: dict[str, Any] = {"type": "result", "request_id": rid, "ok": False}
        try:
            expires_at = float(msg.get("expires_at", 0))
            if expires_at <= time.time():
                raise ValueError("Expired request")

            mtype = msg.get("type")
            if mtype == "command":
                cmd = Command.model_validate(msg["command"])
                outcome = await self.controller.execute_command(cmd, expires_at=expires_at)
                # Publish updated telemetry before sending ack.
                await self._publish_snapshot()
                response.update(outcome)
            elif mtype == "voice":
                if self._voice_lock.locked():
                    raise ValueError("Voice processor busy")
                async with self._voice_lock:
                    raw = base64.b64decode(msg["audio_wav_b64"], validate=True)
                    validate_wav(raw, input_audio=True)
                    remaining = max(1.0, expires_at - time.time())
                    res = await asyncio.wait_for(self.voice_cb(raw), timeout=remaining)
                    validated = VoiceResult.model_validate(res).model_dump()
                    await self._publish_snapshot()
                    response.update(ok=True, result=validated)
            elif mtype == "assistant":
                if self._voice_lock.locked():
                    raise ValueError("Voice processor busy")
                async with self._voice_lock:
                    text = str(msg.get("text", "")).strip()
                    if not text or len(text) > 1000:
                        raise ValueError("Invalid text length")
                    remaining = max(1.0, expires_at - time.time())
                    res = await asyncio.wait_for(self.assistant_cb(text), timeout=remaining)
                    validated = VoiceResult.model_validate(res).model_dump()
                    await self._publish_snapshot()
                    response.update(ok=True, result=validated)
            else:
                raise ValueError(f"Unknown request type: {mtype}")
        except Exception as e:
            response.update(ok=False, error=str(e) or "Request rejected or hardware unavailable")
        self._enqueue(response)

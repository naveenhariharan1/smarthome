"""Authenticated bidirectional LAN WebSocket gateway (WS /ws/mcu) for ESP32-S3."""
from __future__ import annotations

import asyncio
import hmac
import json
import logging
import time
import uuid
from typing import Any

from fastapi import APIRouter, WebSocket, WebSocketDisconnect

from state_manager import StateManager

logger = logging.getLogger("SmartHomeMCUGateway")


class MCUGateway:
    """Manages the authenticated ESP32-S3 WebSocket connection and command acks."""

    def __init__(self, state: StateManager, mcu_token: str) -> None:
        self.state = state
        self.mcu_token = mcu_token
        self._ws: WebSocket | None = None
        self._send_lock = asyncio.Lock()
        self._pending: dict[str, asyncio.Future] = {}

    def _authorized(self, headers: Any, query_params: Any) -> bool:
        if not self.mcu_token:
            return False
        auth = headers.get("authorization", "")
        expected = f"Bearer {self.mcu_token}"
        if auth and hmac.compare_digest(auth.encode(), expected.encode()):
            return True
        tok = query_params.get("token", "")
        return bool(tok) and hmac.compare_digest(tok.encode(), self.mcu_token.encode())

    def is_connected(self) -> bool:
        return self._ws is not None

    async def send_command(self, device_id: str, action: str, timeout: float = 5.0) -> bool:
        ws = self._ws
        if ws is None:
            raise RuntimeError("ESP32-S3 MCU WebSocket offline")
        if len(self._pending) >= 16:
            raise RuntimeError("MCU gateway busy")

        req_id = uuid.uuid4().hex
        fut: asyncio.Future = asyncio.get_running_loop().create_future()
        self._pending[req_id] = fut
        payload = {
            "type": "command",
            "request_id": req_id,
            "expires_at": time.time() + timeout,
            "target_device": device_id,
            "action": action,
        }
        try:
            async with self._send_lock:
                await asyncio.wait_for(ws.send_text(json.dumps(payload)), timeout=2.0)
            res = await asyncio.wait_for(fut, timeout=timeout)
            if not res.get("ok"):
                raise RuntimeError(res.get("error") or "S3 actuation rejected")
            confirmed_state = res.get("state")
            if type(confirmed_state) is not bool:
                raise RuntimeError("S3 ack missing boolean state")
            return confirmed_state
        except TimeoutError as e:
            raise RuntimeError("S3 actuation timed out; outcome unknown") from e
        finally:
            self._pending.pop(req_id, None)

    def _fail_all_pending(self, reason: str) -> None:
        for fut in tuple(self._pending.values()):
            if not fut.done():
                fut.set_result({"ok": False, "error": reason})

    def create_router(self) -> APIRouter:
        router = APIRouter()

        @router.websocket("/ws/mcu")
        async def ws_mcu(ws: WebSocket) -> None:
            if not self._authorized(ws.headers, ws.query_params):
                await ws.close(code=1008)
                return
            await ws.accept()
            if self._ws is not None and self._ws is not ws:
                try:
                    await self._ws.close(code=1001)
                except Exception:
                    pass
                self._fail_all_pending("MCU reconnected")

            self._ws = ws
            client_ip = ws.client.host if ws.client else None
            self.state.set_s3_connection(True, hub_ip=client_ip)
            logger.info(f"[MCU WS] ESP32-S3 connected from {client_ip}")
            try:
                while True:
                    raw = await ws.receive_text()
                    try:
                        msg = json.loads(raw)
                    except Exception:
                        continue
                    mtype = msg.get("type")
                    if mtype == "telemetry":
                        sens = msg.get("sensors") or {}
                        self.state.update_sensors(
                            temperature=sens.get("temperature"),
                            humidity=sens.get("humidity"),
                            gas=sens.get("gas"),
                            gas_alert=sens.get("gas_alert"),
                            motion=sens.get("motion"),
                            hub_ip=msg.get("hub_ip") or client_ip,
                            firmware_version=msg.get("firmware_version"),
                            devices=msg.get("actuators") or msg.get("devices"),
                        )
                    elif mtype == "result":
                        rid = msg.get("request_id")
                        fut = self._pending.get(rid)
                        if fut and not fut.done():
                            fut.set_result(msg)
            except WebSocketDisconnect:
                logger.warning("[MCU WS] ESP32-S3 disconnected.")
            except Exception as e:
                logger.warning(f"[MCU WS] Connection error: {e}")
            finally:
                if self._ws is ws:
                    self._ws = None
                    self._fail_all_pending("ESP32-S3 disconnected; outcome unknown")
                    self.state.set_s3_connection(False)

        return router

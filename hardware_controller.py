"""Centralized hardware controller for ESP32-S3 (device1,3,4,5) and ESP32-C3 (device2)."""
from __future__ import annotations

import asyncio
import logging
import time
from collections import OrderedDict
from typing import Any, Awaitable, Callable

import httpx

from protocol import Command, DEVICES
from state_manager import StateManager

logger = logging.getLogger("SmartHomeHardwareController")


class BalconyClient:
    """Verified HTTP client for ESP32-C3 wireless balcony light (device2)."""

    def __init__(
        self,
        base_url: str = "http://balconylight.local",
        token: str = "",
        timeout: float = 2.0,
        transport: httpx.AsyncBaseTransport | None = None,
    ) -> None:
        self.base_url = base_url.rstrip("/")
        self.token = token
        self.client = httpx.AsyncClient(
            base_url=self.base_url,
            timeout=timeout,
            follow_redirects=False,
            trust_env=False,
            transport=transport,
        )
        self._lock = asyncio.Lock()

    def _headers(self) -> dict[str, str]:
        if not self.token:
            return {}
        return {"Authorization": f"Bearer {self.token}", "X-Auth-Token": self.token}

    async def read_status(self) -> bool:
        r = await self.client.get("/status", headers=self._headers())
        r.raise_for_status()
        data = r.json()
        state = data.get("state")
        if type(state) is bool:
            return state
        if isinstance(state, str) and state.lower() in ("on", "off"):
            return state.lower() == "on"
        raise ValueError(f"Invalid C3 /status response: {data}")

    async def poll(self) -> bool | None:
        async with self._lock:
            try:
                return await self.read_status()
            except Exception:
                return None

    async def set_state(self, desired: bool) -> bool:
        async with self._lock:
            path = "/balcony/on" if desired else "/balcony/off"
            r = await self.client.get(path, headers=self._headers())
            r.raise_for_status()
            confirmed = await self.read_status()
            if confirmed is not desired:
                raise RuntimeError(f"C3 state mismatch: expected {desired}, got {confirmed}")
            return confirmed

    async def close(self) -> None:
        await self.client.aclose()


class HardwareController:
    """Serializes per-device commands, enforces deadlines, deduplicates command IDs, and confirms readback."""

    def __init__(
        self,
        state: StateManager,
        balcony: BalconyClient,
        s3_executor: Callable[[str, str, float], Awaitable[bool]],
    ) -> None:
        self.state = state
        self.balcony = balcony
        self.s3_executor = s3_executor
        self._device_locks: dict[str, asyncio.Lock] = {k: asyncio.Lock() for k in DEVICES}
        self._dedup: OrderedDict[str, tuple[tuple[str, str], dict[str, Any]]] = OrderedDict()
        self._dedup_lock = asyncio.Lock()
        self._poll_task: asyncio.Task | None = None

    async def start(self, poll_interval: float = 2.0) -> None:
        if self._poll_task is None:
            self._poll_task = asyncio.create_task(self._poll_c3_loop(poll_interval))

    async def stop(self) -> None:
        if self._poll_task is not None:
            self._poll_task.cancel()
            try:
                await self._poll_task
            except asyncio.CancelledError:
                pass
            self._poll_task = None
        await self.balcony.close()

    async def _poll_c3_loop(self, interval: float) -> None:
        while True:
            st = await self.balcony.poll()
            if st != self.state.get_device_state("device2"):
                self.state.update_device_state("device2", st)
            await asyncio.sleep(interval)

    async def get_device_state(self, device_id: str) -> bool | None:
        return self.state.get_device_state(device_id)

    async def build_snapshot(self) -> dict[str, Any]:
        return self.state.build_snapshot()

    async def execute_command(self, command: Command | dict[str, Any], expires_at: float | None = None) -> dict[str, Any]:
        cmd = command if isinstance(command, Command) else Command.model_validate(command)
        now = time.time()
        if expires_at is not None and expires_at <= now:
            return {"ok": False, "error": "Request expired before execution"}

        fingerprint = (cmd.target_device, cmd.action)
        async with self._dedup_lock:
            prev = self._dedup.get(cmd.command_id)
            if prev is not None:
                if prev[0] != fingerprint:
                    return {"ok": False, "error": "Command ID reused with different payload"}
                return dict(prev[1])

        async with self._device_locks[cmd.target_device]:
            if expires_at is not None and expires_at <= time.time():
                return {"ok": False, "error": "Request expired while waiting for device lock"}

            if cmd.action == "toggle":
                cur = self.state.get_device_state(cmd.target_device)
                if cur is None:
                    outcome = {"ok": False, "error": f"{cmd.target_device} state unknown; toggle rejected"}
                    await self._cache_outcome(cmd.command_id, fingerprint, outcome)
                    return outcome
                desired = not cur
            elif cmd.action == "turn_on":
                desired = True
            elif cmd.action == "turn_off":
                desired = False
            else:
                return {"ok": False, "error": f"Unsupported action: {cmd.action}"}

            outcome: dict[str, Any] = {"ok": False, "error": "Device unavailable; outcome unknown"}
            try:
                remaining = max(1.0, (expires_at - time.time())) if expires_at is not None else 6.0
                if cmd.target_device == "device2":
                    try:
                        confirmed = await asyncio.wait_for(self.balcony.set_state(desired), timeout=min(remaining, 4.0))
                        self.state.update_device_state("device2", confirmed)
                        outcome = {"ok": True}
                    except Exception as e:
                        self.state.update_device_state("device2", None)
                        outcome = {"ok": False, "error": f"Balcony node failed ({e}); outcome unknown"}
                else:
                    confirmed = await self.s3_executor(cmd.target_device, "on" if desired else "off", min(remaining, 6.0))
                    if confirmed is not desired:
                        raise RuntimeError(f"S3 state mismatch: expected {desired}, got {confirmed}")
                    self.state.update_device_state(cmd.target_device, confirmed)
                    outcome = {"ok": True}
            except Exception as e:
                logger.warning(f"[CTRL] {cmd.target_device} {cmd.action} failed: {e}")
                if outcome["ok"] is False and outcome["error"] == "Device unavailable; outcome unknown":
                    outcome = {"ok": False, "error": str(e) or "Device unavailable; outcome unknown"}
            finally:
                await self._cache_outcome(cmd.command_id, fingerprint, outcome)

            return outcome

    async def _cache_outcome(
        self, command_id: str, fingerprint: tuple[str, str], outcome: dict[str, Any]
    ) -> None:
        async with self._dedup_lock:
            self._dedup[command_id] = (fingerprint, dict(outcome))
            self._dedup.move_to_end(command_id)
            while len(self._dedup) > 2048:
                self._dedup.popitem(last=False)

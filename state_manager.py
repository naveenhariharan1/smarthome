"""Authoritative hardware-confirmed state manager for SmartHome v4.0."""
from __future__ import annotations

import math
import threading
import time
from typing import Any, Callable

from protocol import DEVICES, Snapshot, VOICE_STATES


class StateManager:
    """Tracks hardware-confirmed device & sensor states with per-sensor staleness."""

    def __init__(self, hub_id: str = "home_hub_01", stale_seconds: float = 30.0) -> None:
        self.hub_id = hub_id
        self.stale_seconds = stale_seconds
        self._lock = threading.RLock()
        self._on_change: list[Callable[[], None]] = []

        # All device states start unconfirmed (None) until hardware reports them.
        self._device_states: dict[str, bool | None] = {k: None for k in DEVICES}
        self._device_updated: dict[str, float] = {k: 0.0 for k in DEVICES}

        self._sensors: dict[str, Any] = {
            "temperature": None,
            "humidity": None,
            "gas": None,
            "gas_alert": False,
            "motion": None,
        }
        self._sensor_updated: dict[str, float] = {
            "temperature": 0.0,
            "humidity": 0.0,
            "gas": 0.0,
            "motion": 0.0,
        }

        self.s3_connected: bool = False
        self.hub_ip: str | None = None
        self.firmware_version: str | None = None
        self.voice_state: str = "idle"

    def add_change_listener(self, cb: Callable[[], None]) -> None:
        with self._lock:
            self._on_change.append(cb)

    def _notify(self) -> None:
        for cb in tuple(self._on_change):
            try:
                cb()
            except Exception:
                pass

    def set_voice_state(self, state: str) -> None:
        if state not in VOICE_STATES:
            raise ValueError(f"Invalid voice_state: {state}")
        with self._lock:
            if self.voice_state == state:
                return
            self.voice_state = state
        self._notify()

    def set_s3_connection(
        self,
        connected: bool,
        *,
        hub_ip: str | None = None,
        firmware_version: str | None = None,
    ) -> None:
        with self._lock:
            self.s3_connected = connected
            if hub_ip is not None:
                self.hub_ip = hub_ip
            if firmware_version is not None:
                self.firmware_version = firmware_version
            if not connected:
                for dev in ("device1", "device3", "device4", "device5"):
                    self._device_states[dev] = None
                    self._device_updated[dev] = 0.0
                for s in ("temperature", "humidity", "gas", "motion"):
                    self._sensors[s] = None
                    self._sensor_updated[s] = 0.0
                self._sensors["gas_alert"] = False
        self._notify()

    def update_device_state(self, device_id: str, state: bool | None) -> None:
        if device_id not in DEVICES:
            raise ValueError(f"Unknown device: {device_id}")
        with self._lock:
            self._device_states[device_id] = state
            self._device_updated[device_id] = time.time() if state is not None else 0.0
        self._notify()

    def get_device_state(self, device_id: str) -> bool | None:
        if device_id not in DEVICES:
            raise ValueError(f"Unknown device: {device_id}")
        now = time.time()
        with self._lock:
            if device_id != "device2" and not self.s3_connected and (now - self._device_updated[device_id] > self.stale_seconds):
                return None
            return self._device_states[device_id]

    def update_sensors(
        self,
        *,
        temperature: float | None = None,
        humidity: float | None = None,
        gas: float | None = None,
        gas_alert: bool | None = None,
        motion: bool | None = None,
        hub_ip: str | None = None,
        firmware_version: str | None = None,
        devices: dict[str, bool] | None = None,
    ) -> None:
        now = time.time()
        with self._lock:
            if hub_ip:
                self.hub_ip = hub_ip
            if firmware_version:
                self.firmware_version = firmware_version
            if temperature is not None and math.isfinite(temperature) and -40.0 <= temperature <= 80.0:
                self._sensors["temperature"] = float(temperature)
                self._sensor_updated["temperature"] = now
            if humidity is not None and math.isfinite(humidity) and 0.0 <= humidity <= 100.0:
                self._sensors["humidity"] = float(humidity)
                self._sensor_updated["humidity"] = now
            if gas is not None and math.isfinite(gas) and gas >= 0.0:
                self._sensors["gas"] = float(gas)
                self._sensor_updated["gas"] = now
                self._sensors["gas_alert"] = bool(gas_alert) if gas_alert is not None else (float(gas) > 2000.0)
            if motion is not None:
                self._sensors["motion"] = bool(motion)
                self._sensor_updated["motion"] = now
            if devices:
                for dev_id, st in devices.items():
                    if dev_id in DEVICES and dev_id != "device2":
                        self._device_states[dev_id] = bool(st)
                        self._device_updated[dev_id] = now
        self._notify()

    def get_sensor_reading(self, name: str) -> dict[str, Any] | None:
        now = time.time()
        with self._lock:
            if name not in self._sensor_updated:
                return None
            if (now - self._sensor_updated[name]) > self.stale_seconds:
                return None
            val = self._sensors[name]
            if val is None:
                return None
            units = {"temperature": "°C", "humidity": "%", "gas": "ppm", "motion": "bool"}
            out: dict[str, Any] = {"value": val, "unit": units[name]}
            if name == "gas":
                out["alert"] = bool(self._sensors["gas_alert"])
            return out

    def build_snapshot(self) -> dict[str, Any]:
        now = time.time()
        with self._lock:
            def fresh(key: str) -> bool:
                return self._sensor_updated[key] > 0.0 and (now - self._sensor_updated[key]) <= self.stale_seconds

            temp = self._sensors["temperature"] if fresh("temperature") else None
            hum = self._sensors["humidity"] if fresh("humidity") else None
            gas = self._sensors["gas"] if fresh("gas") else None
            gas_alert = bool(self._sensors["gas_alert"]) if (gas is not None) else False
            motion = self._sensors["motion"] if fresh("motion") else None

            actuators: dict[str, dict[str, Any]] = {}
            for dev_id, (name, kind) in DEVICES.items():
                st = self._device_states[dev_id]
                if dev_id != "device2" and not self.s3_connected:
                    if self._device_updated[dev_id] == 0.0 or (now - self._device_updated[dev_id]) > self.stale_seconds:
                        st = None
                actuators[dev_id] = {
                    "name": name,
                    "type": kind,
                    "state": st,
                    "wireless": dev_id == "device2",
                }

            snap = Snapshot.model_validate({
                "hub_id": self.hub_id,
                "status": "online",
                "timestamp": now,
                "hub_ip": self.hub_ip,
                "voice_state": self.voice_state,
                "firmware_version": self.firmware_version,
                "sensors": {
                    "temperature": {"value": temp, "unit": "°C"},
                    "humidity": {"value": hum, "unit": "%"},
                    "gas": {"value": gas, "unit": "ppm", "alert": gas_alert},
                    "motion": {"detected": motion},
                },
                "actuators": actuators,
            })
            return snap.model_dump()

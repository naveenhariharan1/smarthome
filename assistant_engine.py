"""Shared assistant engine: wake-word, fast-path classifier, Groq/LM Studio LLM, and deterministic action validator."""
from __future__ import annotations

import json
import logging
import os
import re
import time
import uuid
from typing import Any

import requests

from hardware_controller import HardwareController
from protocol import DEVICES
from state_manager import StateManager

logger = logging.getLogger("SmartHomeAssistantEngine")

WAKE_WORDS = [
    "computer",
    "computers",
    "computer's",
    "compute",
    "hey computer",
    "hey computers",
    "jarvis",
    "hey jarvis",
    "alexa",
    "smart home",
    "assistant",
    "hey assistant",
]

ALL_LIGHTS = ("device1", "device2", "device3", "device5")
ALL_DEVICES = ("device1", "device2", "device3", "device4", "device5")


def check_wake_word(text: str) -> tuple[bool, str | None, str]:
    clean = re.sub(r"[^\w\s]", " ", text.lower())
    clean = re.sub(r"\s+", " ", clean).strip()
    for ww in sorted(WAKE_WORDS, key=len, reverse=True):
        m = re.search(rf"\b{re.escape(ww)}\b", clean)
        if m:
            rest = (clean[: m.start()] + " " + clean[m.end() :]).strip()
            rest = re.sub(r"\s+", " ", rest).strip()
            return True, ww, rest
    return False, None, text.strip()


def clean_ai_answer(raw_text: str) -> str:
    text = re.sub(r"<think>.*?</think>", "", raw_text, flags=re.DOTALL)
    text = re.sub(r"<thought>.*?</thought>", "", text, flags=re.DOTALL)
    lines = [l.strip() for l in text.split("\n") if l.strip()]
    cleaned = []
    for line in lines:
        lower = line.lower()
        if re.match(r"^(\*\*|\#+|\*)\s*(refine|shorten|apply|constraint|thought|thinking|summary|note|draft|step)", lower):
            continue
        if re.match(r"^\*\*[^*]+\*\*$", line) or line.startswith("#"):
            continue
        cleaned.append(line)
    out = " ".join(cleaned) if cleaned else text
    out = re.sub(r"[\*#`_]", "", out)
    out = re.sub(r"^(AI:|Answer:)\s*", "", out, flags=re.IGNORECASE)
    return re.sub(r"\s+", " ", out).strip()


def is_informational_question(text: str) -> bool:
    """Returns True for read-only questions so an LLM cannot sneak in device actuations."""
    t = text.strip().lower()
    if t.endswith("?"):
        return True
    return bool(re.match(
        r"^(what|is|are|which|how|why|when|where|who|can you tell|tell me|check|status of)\b",
        t,
    ))


def validate_action_plan(actions: list[dict[str, str]], original_text: str) -> tuple[bool, list[dict[str, str]], str]:
    """Deterministic safety boundary between AI/NLU output and hardware execution."""
    if not actions:
        return True, [], ""
    if is_informational_question(original_text):
        return False, [], "Informational question cannot trigger hardware actuation"

    seen: dict[str, str] = {}
    validated: list[dict[str, str]] = []
    for item in actions:
        if not isinstance(item, dict):
            return False, [], "Malformed action item"
        dev = str(item.get("device", "")).strip().lower().replace(" ", "")
        act = str(item.get("action", "")).strip().lower().replace("turn_", "")
        if dev not in DEVICES:
            return False, [], f"Unknown device: {dev}"
        if act not in ("on", "off"):
            return False, [], f"Invalid action: {act}"
        if dev in seen and seen[dev] != act:
            return False, [], f"Conflicting actions for {dev}"
        if dev not in seen:
            seen[dev] = act
            validated.append({"device": dev, "action": act})
    return True, validated, ""


class AssistantEngine:
    """Unified NLU + Groq/LM Studio + validated hardware execution engine."""

    def __init__(
        self,
        state: StateManager,
        controller: HardwareController,
        device_catalog: dict[str, dict[str, Any]],
    ) -> None:
        self.state = state
        self.controller = controller
        self.device_catalog = device_catalog

    def _match_device(self, clause: str) -> str | None:
        candidates = sorted(
            ((len(alias), dev_key, alias) for dev_key, info in self.device_catalog.items() for alias in info.get("aliases", [])),
            key=lambda x: x[0],
            reverse=True,
        )
        for _, dev_key, alias in candidates:
            if alias in clause:
                return dev_key
        for dev_key, info in self.device_catalog.items():
            if info.get("room", "") in clause and info.get("device", "") in clause:
                return dev_key
        if re.search(r"\b(fan|fans)\b", clause):
            return "device4"
        if re.search(r"\b(balcony|porch|outdoor|outside|gate|garden|patio|veranda)\b", clause):
            return "device2"
        if re.search(r"\b(kitchen)\b", clause):
            return "device3"
        if re.search(r"\b(living room|hall)\b", clause):
            return "device5"
        if re.search(r"\b(bedroom)\b", clause):
            return "device1"
        return None

    def classify_text(self, text: str) -> dict[str, Any]:
        original = text.strip()
        clean = re.sub(r"[^\w\s]", " ", original.lower())
        clean = re.sub(r"\s+", " ", clean).strip()

        # 1. Explicit group / all-device rules (deterministic fast-path)
        if re.search(r"\b(turn|switch)\s+off\s+(all\s+(the\s+)?(appliances|devices)|everything)\b|\ball\s+(appliances|devices)\s+off\b", clean):
            return {
                "type": "multi_actuation",
                "actions": [{"device": d, "action": "off"} for d in ALL_DEVICES],
                "reply": "All appliances turned off.",
            }
        if re.search(r"\b(turn|switch)\s+on\s+(all\s+(the\s+)?(appliances|devices)|everything)\b|\ball\s+(appliances|devices)\s+on\b", clean):
            return {
                "type": "multi_actuation",
                "actions": [{"device": d, "action": "on"} for d in ALL_DEVICES],
                "reply": "All appliances turned on.",
            }
        if re.search(r"\b(turn|switch)\s+off\s+(all\s+(the\s+)?lights|every\s+light)\b|\ball\s+lights\s+off\b", clean):
            return {
                "type": "multi_actuation",
                "actions": [{"device": d, "action": "off"} for d in ALL_LIGHTS],
                "reply": "All lights turned off.",
            }
        if re.search(r"\b(turn|switch)\s+on\s+(all\s+(the\s+)?lights|every\s+light)\b|\ball\s+lights\s+on\b", clean):
            return {
                "type": "multi_actuation",
                "actions": [{"device": d, "action": "on"} for d in ALL_LIGHTS],
                "reply": "All lights turned on.",
            }

        # 2. Explicit mixed/compound clauses joined by "and" (e.g. "turn on bedroom light and switch off kitchen light")
        if " and " in clean and not is_informational_question(original):
            clauses = [c.strip() for c in clean.split(" and ") if c.strip()]
            if len(clauses) >= 2:
                compound_actions: list[dict[str, str]] = []
                last_act: str | None = None
                all_matched = True
                for clause in clauses:
                    act = None
                    if re.search(r"\b(turn off|switch off|deactivate|stop|shut down|off)\b", clause):
                        act = "off"
                    elif re.search(r"\b(turn on|switch on|activate|start|on)\b", clause):
                        act = "on"
                    else:
                        act = last_act
                    dev = self._match_device(clause)
                    if act and dev:
                        compound_actions.append({"device": dev, "action": act})
                        last_act = act
                    else:
                        all_matched = False
                        break
                if all_matched and len(compound_actions) >= 2:
                    ok, val, _ = validate_action_plan(compound_actions, original)
                    if ok:
                        return {"type": "multi_actuation", "actions": val, "reply": ""}

        # 3. Read-only device status questions (e.g. "is the balcony light on?")
        status_q = re.search(r"\b(?:is|are)\s+(?:the\s+)?(.+?)\s+(on|off|running|connected)\b", clean)
        if status_q:
            dev = self._match_device(status_q.group(1))
            if dev:
                return {"type": "device_status_query", "target_device": dev}

        # 4. Single-device command (unless it's a question)
        if not is_informational_question(original):
            action = None
            if re.search(r"\b(turn off|switch off|deactivate|stop|shut down|off)\b", clean):
                action = "off"
            elif re.search(r"\b(turn on|switch on|activate|start|on)\b", clean):
                action = "on"
            if action:
                dev = self._match_device(clean)
                if dev:
                    info = self.device_catalog[dev]
                    return {
                        "type": "actuation",
                        "target_device": dev,
                        "device_name": info["name"],
                        "device": info["device"],
                        "room": info["room"],
                        "action": action,
                    }
                if re.search(r"\b(light|lights|lamp)\b", clean):
                    return {"type": "unknown_command", "message": "Ambiguous light target; specify bedroom, balcony, kitchen, or living room.", "transcript": original}
                return {"type": "unknown_command", "message": "Device not identified.", "transcript": original}

        # 5. Sensor queries
        sensor_terms = {
            "temperature": ("temperature", "room temperature", "current temperature", "how hot", "how cold"),
            "humidity": ("humidity", "humidity level", "room humidity", "current humidity"),
            "gas": ("gas", "gas level", "smoke", "smoke level", "air quality"),
            "motion": ("motion", "motion detected", "is someone there", "pir sensor", "movement"),
        }
        for param, terms in sensor_terms.items():
            if any(re.search(rf"\b{re.escape(t)}\b", clean) for t in terms):
                reading = self.state.get_sensor_reading(param)
                if reading is None:
                    return {"type": "sensor_query", "parameter": param, "status": "data_unavailable", "message": f"The {param} reading is currently unavailable."}
                return {"type": "sensor_query", "parameter": param, **reading}

        return {"type": "general_query", "question": original}

    def _build_llm_prompt(self) -> str:
        snap = self.state.build_snapshot()
        s = snap["sensors"]
        devs = "\n".join(
            f"- {k}: {v['name']} = {'ON' if v['state'] is True else ('OFF' if v['state'] is False else 'UNKNOWN')}"
            for k, v in snap["actuators"].items()
        )
        return (
            "You are 'Computer', a smart home assistant. Reply ONLY with a single JSON object:\n"
            '{"actions":[{"device":"device1","action":"on"}],"reply":"short spoken sentence"}\n'
            "Rules:\n"
            "- device must be one of device1..device5; action must be 'on' or 'off'.\n"
            "- For questions about status or general knowledge, actions MUST be [].\n"
            "- Never invent sensor readings if a value is null.\n"
            "- Scenes: 'good night' = lights (device1,2,3,5) off + device4 on; 'leaving' = device1,3,4,5 off + device2 on.\n"
            "- Keep reply plain text under 20 words.\n"
            f"Devices:\n{devs}\n"
            f"Sensors: Temp={s['temperature']['value']}°C, Humidity={s['humidity']['value']}%, "
            f"Gas={s['gas']['value']}ppm (alert={s['gas']['alert']}), Motion={s['motion']['detected']}"
        )

    def _call_llm(self, base_url: str, model: str, api_key: str, timeout: float, text: str) -> dict[str, Any] | None:
        headers = {"Content-Type": "application/json"}
        if api_key:
            headers["Authorization"] = f"Bearer {api_key}"
        tools = [
            {
                "type": "function",
                "function": {
                    "name": "set_devices",
                    "description": "Turn smart home devices on or off.",
                    "parameters": {
                        "type": "object",
                        "properties": {
                            "actions": {
                                "type": "array",
                                "items": {
                                    "type": "object",
                                    "properties": {
                                        "device": {"type": "string", "enum": list(ALL_DEVICES)},
                                        "action": {"type": "string", "enum": ["on", "off"]},
                                    },
                                    "required": ["device", "action"],
                                },
                            },
                            "reply": {"type": "string"},
                        },
                        "required": ["actions", "reply"],
                    },
                },
            }
        ]
        payload = {
            "model": model,
            "messages": [
                {"role": "system", "content": self._build_llm_prompt()},
                {"role": "user", "content": text},
            ],
            "tools": tools,
            "tool_choice": "auto",
            "temperature": 0,
            "max_tokens": 220,
        }
        r = requests.post(f"{base_url.rstrip('/')}/chat/completions", json=payload, headers=headers, timeout=timeout)
        r.raise_for_status()
        msg = r.json()["choices"][0]["message"]

        # 1. Structured tool_calls path
        tcalls = msg.get("tool_calls") or []
        if tcalls:
            fn = tcalls[0].get("function") or {}
            if fn.get("name") == "set_devices":
                args = json.loads(fn.get("arguments") or "{}")
                ok, val, err = validate_action_plan(args.get("actions") or [], text)
                if not ok:
                    return {"actions": [], "reply": err}
                return {"actions": val, "reply": clean_ai_answer(str(args.get("reply") or "Done."))}

        # 2. JSON text fallback
        raw = (msg.get("content") or "") + "\n" + (msg.get("reasoning_content") or "")
        raw_clean = re.sub(r"<think>.*?</think>", "", raw, flags=re.DOTALL)
        m = re.search(r"\{.*\}", raw_clean, flags=re.DOTALL)
        if m:
            try:
                data = json.loads(m.group(0))
                ok, val, err = validate_action_plan(data.get("actions") or [], text)
                if not ok:
                    return {"actions": [], "reply": err}
                return {"actions": val, "reply": clean_ai_answer(str(data.get("reply") or "Done."))}
            except Exception:
                pass
        plain = clean_ai_answer(msg.get("content") or "")
        return {"actions": [], "reply": plain} if plain else None

    def run_smart_agent(self, command: str) -> dict[str, Any]:
        """Groq-first with automatic LM Studio fallback; deterministic offline reply if both fail."""
        attempts: list[tuple[str, str, str, str, float]] = []
        groq_key = os.getenv("GROQ_API_KEY", "").strip()
        if groq_key:
            attempts.append((
                "groq",
                "https://api.groq.com/openai/v1",
                os.getenv("GROQ_MODEL", "openai/gpt-oss-20b").strip(),
                groq_key,
                6.0,
            ))
        local_url = os.getenv("OPENAI_BASE_URL", "http://127.0.0.1:1234/v1").strip()
        local_model = os.getenv("OPENAI_MODEL", "google/gemma-4-e4b").strip()
        if local_url and local_model:
            attempts.append(("local", local_url, local_model, os.getenv("OPENAI_API_KEY", "").strip(), float(os.getenv("LOCAL_LLM_TIMEOUT", "8.0"))))

        for source, url, model, key, timeout in attempts:
            try:
                res = self._call_llm(url, model, key, timeout, command)
                if res is not None:
                    res["source"] = source
                    return res
            except Exception as e:
                logger.warning(f"[AGENT {source}] Failed ({e}), trying fallback.")
        return {"actions": [], "reply": "AI assistant unavailable. Direct device commands still work.", "source": "offline"}

    async def execute_actions(self, actions: list[dict[str, str]]) -> tuple[list[str], list[str]]:
        """Executes validated actions via HardwareController and reports successes/failures truthfully."""
        succeeded: list[str] = []
        failed: list[str] = []
        for a in actions:
            dev = a["device"]
            act = "turn_on" if a["action"] == "on" else "turn_off"
            res = await self.controller.execute_command({
                "command_id": f"cmd_{uuid.uuid4().hex[:12]}",
                "target_device": dev,
                "action": act,
            })
            name = DEVICES[dev][0]
            if res.get("ok"):
                succeeded.append(f"{name} {'on' if a['action'] == 'on' else 'off'}")
            else:
                failed.append(f"{name} failed ({res.get('error', 'unavailable')})")
        return succeeded, failed

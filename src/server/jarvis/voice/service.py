"""The server side of the voice link: MQTT <-> Whisper.

The ESP32 wakes up on a double clap by itself, then streams the command's audio:
    jarvis/<device>/wake       JSON  {"session", "source": "claps"/"button"/"server"}
    jarvis/<device>/audio      bytes session (u16 LE) + seq (u16 LE) + 16-bit PCM, 16 kHz mono
    jarvis/<device>/audio/end  JSON  {"session", "chunks", "samples", "reason"}
This service puts the chunks back together, runs Whisper, saves the recording
in data/recordings/<device>/ and answers on
    jarvis/<device>/stt        JSON  {"session", "ok", "text", "command", "reason", ...}
It also follows jarvis/<device>/status and /event for the settings page, and
sends jarvis/<device>/cmd (listen, stop, clap_db, brightness...).
"""

from __future__ import annotations

import json
import logging
import queue
import socket
import threading
import time
import wave
from collections import deque
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path

import numpy as np
import paho.mqtt.client as mqtt

from ..brain import Brain
from ..config import SettingsStore
from .broker import EmbeddedBroker
from .stt import SAMPLE_RATE, SpeechToText

log = logging.getLogger(__name__)

SESSION_TIMEOUT_S = 60      # audio without an "end" message is dropped after this
DISPLAY_CHARS = 400         # longest text sent to the matrix (the ESP32's MQTT buffer is 1 KB)


@dataclass
class _Session:
    device: str
    session: int
    started: float = field(default_factory=time.time)
    chunks: dict[int, bytes] = field(default_factory=dict)
    wake: dict = field(default_factory=dict)


def lan_addresses() -> list[str]:
    """This PC's IPv4 addresses on the local network (what goes in the ESP32's config.h)."""
    found: list[str] = []
    try:  # the address used to reach the internet (no packet is sent)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("8.8.8.8", 80))
            found.append(s.getsockname()[0])
    except OSError:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if ip not in found and not ip.startswith("127."):
                found.append(ip)
    except OSError:
        pass
    return found


class VoiceService:
    def __init__(self, settings_store: SettingsStore, data_dir: Path, brain: Brain | None = None) -> None:
        self._settings = settings_store
        self._brain = brain
        self._recordings = data_dir / "recordings"
        self._lock = threading.Lock()
        self._sessions: dict[tuple[str, int], _Session] = {}
        self._jobs: queue.Queue = queue.Queue()
        self._devices: dict[str, dict] = {}
        self._transcripts: deque = deque(maxlen=30)
        self._stt = SpeechToText()
        self._broker: EmbeddedBroker | None = None
        self._broker_error = ""
        self._connected = False
        self._client: mqtt.Client | None = None
        self._host = "127.0.0.1"
        self._port = 1883

    # ------------------------------------------------------------- lifecycle
    def start(self) -> None:
        cfg = self._settings.load().mqtt
        self._port = cfg.port
        if cfg.embedded_broker:
            self._host = "127.0.0.1"
            self._broker = EmbeddedBroker(cfg.port)
            try:
                self._broker.start()
            except RuntimeError as exc:
                # Most likely another broker (Mosquitto) already uses the port: use it.
                self._broker_error = str(exc)
                self._broker = None
                log.warning("%s. Connecting to whatever already listens there.", exc)
        else:
            self._host = cfg.host

        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"jarvis-server-{socket.gethostname()}")
        client.on_connect = self._on_connect
        client.on_disconnect = self._on_disconnect
        client.on_message = self._on_message
        client.reconnect_delay_set(1, 10)
        client.connect_async(self._host, self._port, keepalive=30)
        client.loop_start()
        self._client = client

        threading.Thread(target=self._worker, name="stt-worker", daemon=True).start()
        threading.Thread(target=self._warm_up, name="stt-warmup", daemon=True).start()

    def stop(self) -> None:
        if self._client:
            self._client.loop_stop()
            self._client.disconnect()
        if self._broker:
            self._broker.stop()

    def _warm_up(self) -> None:
        name = self._settings.load().speech.stt_model
        try:
            log.info("Loading Whisper %s (the first time it is downloaded, this can take minutes)...", name)
            self._stt.warm_up(name)
        except Exception:
            log.exception("Could not load Whisper %s", name)

    # ------------------------------------------------------------- MQTT
    def _on_connect(self, client, userdata, flags, reason_code, properties) -> None:
        if reason_code.is_failure:
            log.warning("MQTT connection refused: %s", reason_code)
            return
        self._connected = True
        log.info("Connected to the MQTT broker at %s:%d", self._host, self._port)
        for sub in ("status", "wake", "audio", "audio/end", "event"):
            client.subscribe(f"jarvis/+/{sub}", qos=0)

    def _on_disconnect(self, client, userdata, flags, reason_code, properties) -> None:
        self._connected = False
        log.warning("Disconnected from the MQTT broker (%s), retrying...", reason_code)

    def _on_message(self, client, userdata, msg: mqtt.MQTTMessage) -> None:
        parts = msg.topic.split("/")
        if len(parts) < 3 or parts[0] != "jarvis":
            return
        device, kind = parts[1], "/".join(parts[2:])
        try:
            if kind == "audio":
                self._on_audio(device, msg.payload)
                return
            data = json.loads(msg.payload.decode("utf-8") or "{}")
        except (ValueError, UnicodeDecodeError):
            log.warning("Ignoring a malformed message on %s", msg.topic)
            return
        if kind == "status":
            self._on_status(device, data)
        elif kind == "wake":
            with self._lock:
                key = (device, int(data.get("session", -1)))
                self._sessions.setdefault(key, _Session(device, key[1])).wake = data
            log.info("[%s] woken up (%s)", device, data.get("source"))
        elif kind == "audio/end":
            with self._lock:
                key = (device, int(data.get("session", -1)))
                sess = self._sessions.pop(key, None)
            if sess is None:
                log.warning("[%s] end of session %s without audio", device, key[1])
                return
            self._jobs.put((sess, data))
        elif kind == "event":
            with self._lock:
                dev = self._devices.setdefault(device, {"id": device})
                dev.setdefault("events", deque(maxlen=10)).appendleft({**data, "at": time.time()})
            log.info("[%s] %s %s", device, data.get("event"), data.get("detail", ""))

    def _on_status(self, device: str, data: dict) -> None:
        with self._lock:
            dev = self._devices.setdefault(device, {"id": device})
            was_online = dev.get("status", {}).get("online", False)
            dev["status"] = data
            dev["last_seen"] = time.time()
        if data.get("online") and not was_online:
            log.info("[%s] online (%s)", device, data.get("ip"))
            brightness = self._settings.load().device.matrix_brightness
            self.send_command(device, {"cmd": "brightness", "value": brightness})
        elif not data.get("online") and was_online:
            log.info("[%s] offline", device)

    def _on_audio(self, device: str, payload: bytes) -> None:
        if len(payload) < 4:
            return
        sid = int.from_bytes(payload[0:2], "little")
        seq = int.from_bytes(payload[2:4], "little")
        now = time.time()
        with self._lock:
            sess = self._sessions.setdefault((device, sid), _Session(device, sid))
            sess.chunks[seq] = payload[4:]
            for key in [k for k, s in self._sessions.items() if now - s.started > SESSION_TIMEOUT_S]:
                del self._sessions[key]

    # ------------------------------------------------------------- Whisper
    def _worker(self) -> None:
        while True:
            sess, end = self._jobs.get()
            try:
                self._handle(sess, end)
            except Exception:
                log.exception("[%s] transcription failed", sess.device)
                self._publish_stt(sess.device, {"session": sess.session, "ok": False, "text": "",
                                                "command": "", "reason": "server error"})

    def _handle(self, sess: _Session, end: dict) -> None:
        expected = int(end.get("chunks", len(sess.chunks)))
        missing = [i for i in range(expected) if i not in sess.chunks]
        pcm = np.frombuffer(b"".join(sess.chunks[i] for i in sorted(sess.chunks)), dtype="<i2")
        audio_s = len(pcm) / SAMPLE_RATE
        wav_path = self._save_wav(sess, pcm)

        settings = self._settings.load()
        result = self._stt.transcribe(pcm, settings.speech.stt_model, settings.assistant.language)
        question = result.command or result.text
        answering = bool(self._brain and result.ok and question)
        payload = {
            "session": sess.session,
            "ok": result.ok,
            "text": result.text,
            "command": result.command,
            "reason": result.reason,
            "language": result.language,
            "audio_seconds": round(audio_s, 2),
            "stt_seconds": round(result.seconds, 2),
            # The answer follows as a "say" command: the ESP32 keeps "thinking" until then.
            "answering": answering,
        }
        self._publish_stt(sess.device, payload)
        log.info("[%s] %.1f s of audio (%s%s) -> %s in %.1f s: %s", sess.device, audio_s,
                 end.get("reason"), f", {len(missing)} chunks lost" if missing else "",
                 "OK" if result.ok else f"rejected ({result.reason})", result.seconds,
                 result.raw_text or "(nothing)")
        entry = {
            **payload, "device": sess.device, "raw_text": result.raw_text,
            "end_reason": end.get("reason"), "lost_chunks": len(missing),
            "wake": sess.wake, "wav": wav_path.name if wav_path else None, "at": time.time(),
        }
        if answering:
            entry.update(self.answer(sess.device, question, session=sess.session))
        with self._lock:
            self._transcripts.appendleft(entry)

    def answer(self, device: str, question: str, session: int | None = None) -> dict:
        """Ask the brain and show the answer on the device's matrix. Returns the log fields."""
        ans = self._brain.ask(device, question)
        shown = ans.text if ans.ok else f"Error: {ans.error}"
        cmd = {"cmd": "say", "text": shown[:DISPLAY_CHARS]}
        if session is not None:
            cmd["session"] = session
        self.send_command(device, cmd)
        log.info("[%s] %s -> %s in %.1f s: %s", device, question, ans.backend, ans.seconds,
                 ans.text if ans.ok else f"FAILED ({ans.error})")
        return {"answer": ans.text, "answer_ok": ans.ok, "brain_error": ans.error,
                "brain_seconds": round(ans.seconds, 2), "brain": ans.backend}

    def _save_wav(self, sess: _Session, pcm: np.ndarray) -> Path | None:
        try:
            folder = self._recordings / sess.device
            folder.mkdir(parents=True, exist_ok=True)
            path = folder / f"{datetime.now():%Y%m%d_%H%M%S}_s{sess.session}.wav"
            with wave.open(str(path), "wb") as w:
                w.setnchannels(1)
                w.setsampwidth(2)
                w.setframerate(SAMPLE_RATE)
                w.writeframes(pcm.astype("<i2").tobytes())
            return path
        except OSError:
            log.exception("Could not save the recording")
            return None

    def _publish_stt(self, device: str, payload: dict) -> None:
        if self._client:
            self._client.publish(f"jarvis/{device}/stt", json.dumps(payload, ensure_ascii=False), qos=0)

    # ------------------------------------------------------------- for the web page
    def send_command(self, device: str, payload: dict) -> bool:
        if not self._client or not self._connected:
            return False
        info = self._client.publish(f"jarvis/{device}/cmd", json.dumps(payload), qos=0)
        return info.rc == mqtt.MQTT_ERR_SUCCESS

    def snapshot(self) -> dict:
        with self._lock:
            devices = []
            for dev in self._devices.values():
                d = {k: v for k, v in dev.items() if k != "events"}
                d["events"] = list(dev.get("events", []))
                devices.append(d)
            transcripts = list(self._transcripts)
        return {
            "enabled": True,
            "broker": {
                "embedded": self._broker is not None,
                "error": self._broker_error,
                "host": self._host,
                "port": self._port,
                "connected": self._connected,
                "lan_addresses": lan_addresses(),
            },
            "whisper": {"model": self._stt.model_name, "device": self._stt.device},
            "brain": self._brain is not None,
            "devices": devices,
            "transcripts": transcripts,
        }

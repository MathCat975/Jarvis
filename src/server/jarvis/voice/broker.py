"""A small MQTT broker inside the Jarvis server (amqtt), so nothing else has to be installed.

It listens on every network interface (the ESP32 connects to it over Wi-Fi).
Turn it off in the settings to use another broker instead (e.g. Mosquitto).
"""

from __future__ import annotations

import asyncio
import logging
import os
import threading

log = logging.getLogger(__name__)


class EmbeddedBroker:
    def __init__(self, port: int = 1883) -> None:
        self.port = port
        self._loop: asyncio.AbstractEventLoop | None = None
        self._stop: asyncio.Event | None = None
        self._thread: threading.Thread | None = None
        self._ready = threading.Event()
        self._error: BaseException | None = None

    def start(self, timeout: float = 15.0) -> None:
        """Start in a background thread. Raises if the port can't be opened."""
        for name in ("amqtt", "transitions"):
            logging.getLogger(name).setLevel(logging.WARNING)
        self._thread = threading.Thread(target=self._run, name="mqtt-broker", daemon=True)
        self._thread.start()
        if not self._ready.wait(timeout):
            raise RuntimeError("the MQTT broker did not start in time")
        if self._error:
            raise RuntimeError(f"the MQTT broker could not start on port {self.port}: {self._error}")

    def stop(self) -> None:
        if self._loop and self._stop:
            self._loop.call_soon_threadsafe(self._stop.set)
        if self._thread:
            self._thread.join(timeout=5)

    def _run(self) -> None:
        asyncio.run(self._main())

    async def _main(self) -> None:
        from amqtt.broker import Broker

        self._loop = asyncio.get_running_loop()
        self._stop = asyncio.Event()
        broker = Broker({
            # JARVIS_MQTT_BIND=127.0.0.1 keeps it on this PC only (tests without the board)
            "listeners": {"default": {"type": "tcp", "bind": f"{os.environ.get('JARVIS_MQTT_BIND', '0.0.0.0')}:{self.port}"}},
            "plugins": {"amqtt.plugins.authentication.AnonymousAuthPlugin": {"allow_anonymous": True}},
        })
        try:
            await broker.start()
        except BaseException as exc:  # port already used (another broker running?)
            self._error = exc
            self._ready.set()
            return
        log.info("MQTT broker listening on port %d", self.port)
        self._ready.set()
        await self._stop.wait()
        await broker.shutdown()

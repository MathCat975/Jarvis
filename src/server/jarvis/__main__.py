"""Start Jarvis:  python -m jarvis   (from src/server), or .\\start.ps1 at the repo root.

Runs the settings page (127.0.0.1 only) and the voice service: the MQTT link
with the ESP32, Whisper speech-to-text, and the brain that answers.
"""

from __future__ import annotations

import argparse
import json
import logging
import socket
import sys
import threading
import urllib.request
import webbrowser

import uvicorn

from .brain import Brain
from .config import SecretStore, SettingsStore, default_data_dir
from .web import create_app

HOST = "127.0.0.1"  # local only: the page holds your API key, keep it off the network


def port_in_use(port: int) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        return s.connect_ex((HOST, port)) == 0


def is_jarvis(port: int) -> bool:
    """True if what's listening on the port is already a Jarvis server."""
    try:
        with urllib.request.urlopen(f"http://{HOST}:{port}/api/state", timeout=2) as r:
            return "settings" in json.load(r)
    except (OSError, ValueError):
        return False


def main() -> None:
    parser = argparse.ArgumentParser(description="Jarvis config page")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--no-browser", action="store_true", help="don't open the page automatically")
    parser.add_argument("--no-voice", action="store_true", help="settings page only: no MQTT, no Whisper")
    args = parser.parse_args()

    url = f"http://{HOST}:{args.port}/"

    if port_in_use(args.port):
        if is_jarvis(args.port):
            print(f"Jarvis is already running: {url}")
            if not args.no_browser:
                webbrowser.open(url)
            return
        print(f"Port {args.port} is used by another program. Try: .\\start.ps1 --port {args.port + 1}")
        sys.exit(1)

    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(name)s: %(message)s")
    data_dir = default_data_dir()
    settings_store = SettingsStore(data_dir)
    secret_store = SecretStore(data_dir)
    brain = Brain(settings_store, secret_store)

    voice = None
    if not args.no_voice:
        from .voice import VoiceService  # heavy imports only when used

        voice = VoiceService(settings_store, data_dir, brain)
        voice.start()

    app = create_app(settings_store, secret_store, voice, brain)

    print(f"Jarvis config page: {url}  (settings in {data_dir})")
    print("Press Ctrl+C to stop it.")
    if not args.no_browser:
        threading.Timer(1.0, webbrowser.open, args=(url,)).start()

    # The page stays on 127.0.0.1 (see HOST). The MQTT broker, on the other
    # hand, listens on the network for the ESP32.
    try:
        uvicorn.run(app, host=HOST, port=args.port, log_level="warning")
    finally:
        if voice:
            voice.stop()


if __name__ == "__main__":
    main()

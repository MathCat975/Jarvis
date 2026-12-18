"""Start Jarvis:  python -m jarvis   (from src/server), or .\\start.ps1 at the repo root.

Runs the settings page (127.0.0.1 only) and the voice service: the MQTT link
with the ESP32 and Whisper speech-to-text.
"""

from __future__ import annotations

import argparse
import logging
import threading
import webbrowser

import uvicorn

from .config import SecretStore, SettingsStore, default_data_dir
from .web import create_app


def main() -> None:
    parser = argparse.ArgumentParser(description="Jarvis config page")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--no-browser", action="store_true", help="don't open the page automatically")
    parser.add_argument("--no-voice", action="store_true", help="settings page only: no MQTT, no Whisper")
    args = parser.parse_args()

    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(name)s: %(message)s")
    data_dir = default_data_dir()
    settings_store = SettingsStore(data_dir)

    voice = None
    if not args.no_voice:
        from .voice import VoiceService  # heavy imports only when used

        voice = VoiceService(settings_store, data_dir)
        voice.start()

    app = create_app(settings_store, SecretStore(data_dir), voice)

    url = f"http://127.0.0.1:{args.port}/"
    print(f"Jarvis config page: {url}  (settings in {data_dir})")
    if not args.no_browser:
        threading.Timer(1.0, webbrowser.open, args=(url,)).start()

    # 127.0.0.1 only: the page holds your API key, keep it off the network.
    # (The MQTT broker, on the other hand, listens on the network for the ESP32.)
    try:
        uvicorn.run(app, host="127.0.0.1", port=args.port, log_level="warning")
    finally:
        if voice:
            voice.stop()


if __name__ == "__main__":
    main()

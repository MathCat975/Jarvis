"""Start the config page:  python -m jarvis   (from src/server), or .\\start.ps1 at the repo root."""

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
    args = parser.parse_args()

    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(name)s: %(message)s")
    data_dir = default_data_dir()
    app = create_app(SettingsStore(data_dir), SecretStore(data_dir))

    url = f"http://127.0.0.1:{args.port}/"
    print(f"Jarvis config page: {url}  (settings in {data_dir})")
    if not args.no_browser:
        threading.Timer(1.0, webbrowser.open, args=(url,)).start()

    # 127.0.0.1 only: the page holds your API key, keep it off the network.
    uvicorn.run(app, host="127.0.0.1", port=args.port, log_level="warning")


if __name__ == "__main__":
    main()

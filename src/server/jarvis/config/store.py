"""Load and save settings and secrets as JSON files in the data/ folder.

data/ is git-ignored: it holds this PC's settings and the API key.
"""

from __future__ import annotations

import json
import logging
import os
import threading
from pathlib import Path

from pydantic import ValidationError

from .providers import PROVIDERS
from .schema import Settings

log = logging.getLogger(__name__)

SETTINGS_FILE = "settings.json"
SECRETS_FILE = "secrets.json"


def default_data_dir() -> Path:
    """<repo>/data, or the folder in the JARVIS_DATA_DIR environment variable."""
    override = os.environ.get("JARVIS_DATA_DIR")
    if override:
        return Path(override)
    # src/server/jarvis/config/store.py -> repo root is 4 levels up
    return Path(__file__).resolve().parents[4] / "data"


def _write_json_atomic(path: Path, data: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_text(json.dumps(data, indent=2, ensure_ascii=False), encoding="utf-8")
    os.replace(tmp, path)  # never leaves a half-written file behind


class SettingsStore:
    def __init__(self, data_dir: Path) -> None:
        self._path = data_dir / SETTINGS_FILE
        self._lock = threading.Lock()

    def load(self) -> Settings:
        if not self._path.exists():
            return Settings()
        try:
            return Settings.model_validate_json(self._path.read_text(encoding="utf-8"))
        except (ValidationError, ValueError) as exc:
            # Keep the broken file so nothing is lost; fall back to defaults.
            log.warning("Ignoring invalid %s: %s", self._path, exc)
            return Settings()

    def save(self, settings: Settings) -> None:
        with self._lock:
            _write_json_atomic(self._path, settings.model_dump())


class SecretStore:
    """Holds the API keys (one per provider in providers.py).

    Only a masked hint ever leaves this class. In data/secrets.json each key is
    stored as "<provider>_api_key" (e.g. "anthropic_api_key").
    """

    def __init__(self, data_dir: Path) -> None:
        self._path = data_dir / SECRETS_FILE
        self._lock = threading.Lock()

    def _read(self) -> dict:
        if not self._path.exists():
            return {}
        try:
            data = json.loads(self._path.read_text(encoding="utf-8"))
            return data if isinstance(data, dict) else {}
        except ValueError:
            log.warning("Ignoring unreadable %s", self._path)
            return {}

    @staticmethod
    def _name(provider: str) -> str:
        if provider not in PROVIDERS:
            raise KeyError(provider)
        return f"{provider}_api_key"

    def get(self, provider: str) -> str | None:
        """The key saved on the page, else None."""
        return self._read().get(self._name(provider)) or None

    def resolve(self, provider: str) -> str | None:
        """The key to use: the saved one, else the provider's environment variable."""
        return self.get(provider) or os.environ.get(PROVIDERS[provider].env) or None

    def set(self, provider: str, key: str) -> None:
        with self._lock:
            data = self._read()
            data[self._name(provider)] = key
            _write_json_atomic(self._path, data)

    def clear(self, provider: str) -> None:
        with self._lock:
            data = self._read()
            data.pop(self._name(provider), None)
            _write_json_atomic(self._path, data)

    def status(self) -> dict:
        """{provider: {"set", "hint", "env"}}: never the keys themselves."""
        data = self._read()
        out = {}
        for pid, p in PROVIDERS.items():
            key = data.get(self._name(pid)) or None
            out[pid] = {
                "set": key is not None,
                "hint": f"…{key[-4:]}" if key else None,
                "env": bool(os.environ.get(p.env)),
            }
        return out

"""Config web app: a JSON API under /api, and the page from src/front at /.

Meant to run on this PC only (127.0.0.1). Two guards keep other websites
open in the browser from changing settings behind your back:
  * only localhost Host headers are accepted (blocks DNS rebinding);
  * every write must carry the X-Jarvis header, which a cross-site page
    can't send without a CORS preflight this app never approves.
"""

from __future__ import annotations

from pathlib import Path
from typing import Literal, get_args

from fastapi import FastAPI, HTTPException, Request
from fastapi.middleware.trustedhost import TrustedHostMiddleware
from fastapi.responses import JSONResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field

from ..config import SecretStore, Settings, SettingsStore
from ..config.providers import PROVIDERS, provider_options
from ..config.schema import BaudRate, ClaudeModel, Effort, Language, WhisperModel
from ..services.key_check import check_key
from ..services.serial_ports import list_serial_ports

# The page itself lives in src/front (src/server/jarvis/web/app.py -> src/front)
FRONT_DIR = Path(__file__).resolve().parents[3] / "front"
WRITE_METHODS = {"POST", "PUT", "PATCH", "DELETE"}

MODEL_LABELS = {
    "claude-opus-5-5": "Claude Opus 5.5 (smartest)",
    "claude-sonnet-5-5": "Claude Sonnet 5.5 (balanced)",
    "claude-haiku-5-5": "Claude Haiku 5.5 (fastest, cheapest)",
}


class VoiceCommandIn(BaseModel):
    cmd: Literal["listen", "stop", "clap_db"]
    # clap_db: how loud a clap must be, in dB above the room noise
    value: float | None = Field(None, ge=8, le=40)


class AskIn(BaseModel):
    text: str = Field(min_length=1, max_length=1000)
    show: bool = False      # also scroll the answer on every connected ESP32


class ApiKeyIn(BaseModel):
    api_key: str = Field(min_length=1, max_length=300)


def _options() -> dict:
    """Choices for the page's dropdowns, taken from the schema itself."""
    return {
        "models": [{"value": m, "label": MODEL_LABELS.get(m, m)} for m in get_args(ClaudeModel)],
        "efforts": list(get_args(Effort)),
        "languages": list(get_args(Language)),
        "stt_models": list(get_args(WhisperModel)),
        "baud_rates": list(get_args(BaudRate)),
        "providers": provider_options(),
        "brains": [
            {"value": "claude", "label": "Claude (Anthropic)"},
            {"value": "compatible", "label": "OpenAI-compatible site (DeepSeek…)"},
        ],
    }


def create_app(settings_store: SettingsStore, secret_store: SecretStore, voice=None, brain=None) -> FastAPI:
    app = FastAPI(title="Jarvis config", docs_url=None, redoc_url=None)
    app.add_middleware(TrustedHostMiddleware, allowed_hosts=["127.0.0.1", "localhost"])

    @app.middleware("http")
    async def require_write_header(request: Request, call_next):
        if request.method in WRITE_METHODS and request.headers.get("x-jarvis") != "1":
            return JSONResponse({"detail": "Missing X-Jarvis header."}, status_code=403)
        return await call_next(request)

    def state() -> dict:
        return {
            "settings": settings_store.load().model_dump(),
            "secrets": secret_store.status(),
            "options": _options(),
        }

    @app.get("/api/state")
    def get_state() -> dict:
        return state()

    @app.put("/api/settings")
    def put_settings(settings: Settings) -> dict:
        settings_store.save(settings)
        return state()

    def provider_or_404(provider: str):
        p = PROVIDERS.get(provider)
        if p is None:
            raise HTTPException(404, f"Unknown provider: {provider}")
        return p

    @app.put("/api/secrets/{provider}")
    def put_key(provider: str, body: ApiKeyIn) -> dict:
        p = provider_or_404(provider)
        key = body.api_key.strip()
        if len(key) < 8 or any(c.isspace() for c in key):
            raise HTTPException(422, f"That doesn't look like an API key for {p.label}.")
        if p.prefix and not key.startswith(p.prefix):
            raise HTTPException(422, f"That doesn't look like an API key for {p.label} (they start with {p.prefix}).")
        secret_store.set(provider, key)
        return state()

    @app.delete("/api/secrets/{provider}")
    def delete_key(provider: str) -> dict:
        provider_or_404(provider)
        secret_store.clear(provider)
        return state()

    @app.post("/api/check/{provider}")
    def post_check(provider: str) -> dict:
        provider_or_404(provider)
        # For Claude, no key means the SDK's own lookup (env var, `ant auth login`).
        key = secret_store.get(provider) if provider == "anthropic" else secret_store.resolve(provider)
        return check_key(provider, key, settings_store.load())

    @app.post("/api/brain/ask")
    def post_ask(body: AskIn) -> dict:
        """Type a question instead of saying it (same brain, its own memory)."""
        if brain is None:
            raise HTTPException(409, "The brain is off.")
        ans = brain.ask("page", body.text.strip())
        if body.show and ans.ok and voice is not None:
            for dev in voice.snapshot()["devices"]:
                if dev.get("status", {}).get("online"):
                    voice.send_command(dev["id"], {"cmd": "say", "text": ans.text[:400]})
        return {"ok": ans.ok, "text": ans.text, "error": ans.error,
                "seconds": round(ans.seconds, 2), "backend": ans.backend}

    @app.post("/api/brain/forget")
    def post_forget() -> dict:
        if brain is not None:
            brain.forget()
        return {"ok": True}

    @app.get("/api/serial-ports")
    def get_serial_ports() -> list[dict]:
        return list_serial_ports()

    @app.get("/api/voice")
    def get_voice() -> dict:
        if voice is None:
            return {"enabled": False}
        return voice.snapshot()

    @app.post("/api/voice/{device}/cmd")
    def post_voice_cmd(device: str, body: VoiceCommandIn) -> dict:
        if voice is None:
            raise HTTPException(409, "The voice service is off (server started with --no-voice).")
        if not device.replace("-", "").replace("_", "").isalnum() or len(device) > 32:
            raise HTTPException(422, "Bad device id.")
        payload = body.model_dump(exclude_none=True)
        if not voice.send_command(device, payload):
            raise HTTPException(503, "Not connected to the MQTT broker.")
        return {"ok": True}

    app.mount("/", StaticFiles(directory=FRONT_DIR, html=True), name="front")
    return app

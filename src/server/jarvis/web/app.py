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
from ..config.schema import BaudRate, ClaudeModel, Effort, Language, WhisperModel
from ..services.claude_check import check_claude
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
    cmd: Literal["listen", "stop", "enroll", "forget", "sensitivity"]
    value: float | None = Field(None, ge=0.5, le=3.0)
    append: bool = False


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
    }


def create_app(settings_store: SettingsStore, secret_store: SecretStore, voice=None) -> FastAPI:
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

    @app.put("/api/secrets/anthropic")
    def put_anthropic_key(body: ApiKeyIn) -> dict:
        key = body.api_key.strip()
        if not key.startswith("sk-ant-") or any(c.isspace() for c in key):
            raise HTTPException(422, "That doesn't look like an Anthropic API key (they start with sk-ant-).")
        secret_store.set_anthropic_key(key)
        return state()

    @app.delete("/api/secrets/anthropic")
    def delete_anthropic_key() -> dict:
        secret_store.clear_anthropic_key()
        return state()

    @app.post("/api/check/claude")
    def post_check_claude() -> dict:
        model = settings_store.load().claude.model
        return check_claude(secret_store.get_anthropic_key(), model)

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
        if not payload.get("append"):
            payload.pop("append", None)
        if not voice.send_command(device, payload):
            raise HTTPException(503, "Not connected to the MQTT broker.")
        return {"ok": True}

    app.mount("/", StaticFiles(directory=FRONT_DIR, html=True), name="front")
    return app
